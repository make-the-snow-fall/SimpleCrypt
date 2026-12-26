/*
 JNI entry points for the FAT filesystem inside an opened VeraCrypt volume.
*/

#include "vc_vera_headers.h"

#include "vc_jni_util.h"
#include "vc_session.h"

#include <cstring>
#include <sstream>
#include <string>
#include <vector>

using namespace vcandroid;

namespace
{
	std::shared_ptr <Session> RequireSession (JNIEnv *env, jlong handle)
	{
		std::shared_ptr <Session> session = FindSession (handle);

		if (!session)
		{
			ThrowVcException (env, kErrorNotFound, "the volume handle is not valid");
			return std::shared_ptr <Session> ();
		}

		return session;
	}

	std::shared_ptr <Session> RequireMountedSession (JNIEnv *env, jlong handle)
	{
		std::shared_ptr <Session> session = RequireSession (env, handle);

		if (!session)
			return session;

		if (!session->fs && !session->exfatFs)
		{
			ThrowVcException (env, kErrorNotMounted, "the filesystem has not been mounted");
			return std::shared_ptr <Session> ();
		}

		return session;
	}

	// FatFs and ExFatFs expose the same surface, so the JNI layer routes through
	// this helper instead of branching at every call site. decltype does not
	// evaluate its operand, so referencing session.fs here is safe even when the
	// pointer is null.
	template <typename Fn>
	auto WithFs (Session &session, Fn &&fn) -> decltype (fn (*session.fs))
	{
		if (session.fs)
			return fn (*session.fs);

		if (session.exfatFs)
			return fn (*session.exfatFs);

		throw fat::Error ("the filesystem has not been mounted");
	}

	std::string EntryToJson (const fat::DirEntry &entry)
	{
		std::ostringstream json;

		json << "{"
			<< "\"name\":\"" << JsonEscape (entry.name) << "\""
			<< ",\"directory\":" << (entry.isDirectory ? "true" : "false")
			<< ",\"readOnly\":" << (entry.isReadOnly ? "true" : "false")
			<< ",\"hidden\":" << (entry.isHidden ? "true" : "false")
			<< ",\"system\":" << (entry.isSystem ? "true" : "false")
			<< ",\"size\":" << entry.size
			<< ",\"modified\":" << entry.modifiedTime
			<< ",\"created\":" << entry.createdTime
			<< "}";

		return json.str ();
	}
}

extern "C"
{
	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsMount (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <Session> session = RequireSession (env, handle);

			if (!session)
				return nullptr;

			std::lock_guard <std::mutex> lock (session->ioMutex);

			// Mounting twice would throw away the cache of the previous instance,
			// including sectors that have not been flushed yet.
			if (!session->fs && !session->exfatFs)
			{
				if (!session->device)
				{
					ThrowVcException (env, kErrorGeneric, "the volume data area is not available");
					return nullptr;
				}

				// The OEM name in the boot sector decides which implementation
				// applies; both share the 0x55AA boot signature.
				uint8_t boot[512];
				session->device->Read (0, boot, sizeof (boot));

				if (memcmp (boot + 3, "NTFS    ", 8) == 0)
				{
					ThrowVcException (env, kErrorUnsupported,
						"NTFS is handled by the bundled user-space NTFS-3G backend");
					return nullptr;
				}

				if (memcmp (boot + 3, "EXFAT   ", 8) == 0)
				{
					auto fs = std::make_shared <fat::ExFatFs> (session->device);
					fs->Mount ();
					session->exfatFs = fs;
				}
				else
				{
					auto fs = std::make_shared <fat::FatFs> (session->device);
					fs->Mount ();
					session->fs = fs;
				}
			}

			const fat::FsInfo &info = session->fs
				? session->fs->Info ()
				: session->exfatFs->Info ();

			std::ostringstream json;

			json << "{"
				<< "\"type\":\"" << JsonEscape (info.typeName) << "\""
				<< ",\"label\":\"" << JsonEscape (info.volumeLabel) << "\""
				<< ",\"bytesPerSector\":" << info.bytesPerSector
				<< ",\"sectorsPerCluster\":" << info.sectorsPerCluster
				<< ",\"clusterSize\":" << info.clusterSize
				<< ",\"totalClusters\":" << info.totalClusters
				<< ",\"totalBytes\":" << info.totalBytes
				<< ",\"freeBytes\":" << WithFs (*session, [] (auto &fs) { return fs.FreeBytes (); })
				<< "}";

			return env->NewStringUTF (json.str ().c_str ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsUnmount (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <Session> session = RequireSession (env, handle);

			if (!session)
				return;

			std::lock_guard <std::mutex> lock (session->ioMutex);

			if (session->fs)
			{
				session->fs->Flush ();
				session->fs.reset ();
			}

			if (session->exfatFs)
			{
				session->exfatFs->Flush ();
				session->exfatFs.reset ();
			}
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsFlush (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return;

			std::lock_guard <std::mutex> lock (session->ioMutex);

			WithFs (*session, [] (auto &fs) { fs.Flush (); });

			if (session->volume)
				session->volume->GetFile ()->Flush ();
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsList (
		JNIEnv *env, jclass, jlong handle, jstring jpath)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return nullptr;

			std::string path = ToStdString (env, jpath);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			std::vector <fat::DirEntry> entries = WithFs (*session,
				[&] (auto &fs) { return fs.ListDirectory (path); });

			std::ostringstream json;
			json << "[";

			for (size_t i = 0; i < entries.size (); i++)
			{
				if (i != 0)
					json << ",";

				json << EntryToJson (entries[i]);
			}

			json << "]";

			return env->NewStringUTF (json.str ().c_str ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsStat (
		JNIEnv *env, jclass, jlong handle, jstring jpath)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return nullptr;

			std::string path = ToStdString (env, jpath);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			fat::DirEntry entry = WithFs (*session,
				[&] (auto &fs) { return fs.Stat (path); });

			return env->NewStringUTF (EntryToJson (entry).c_str ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT jbyteArray JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsRead (
		JNIEnv *env, jclass, jlong handle, jstring jpath, jlong offset, jint length)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return nullptr;

			std::string path = ToStdString (env, jpath);

			if (length <= 0)
				return ToByteArray (env, nullptr, 0);

			std::vector <uint8_t> buffer ((size_t) length);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			size_t read = WithFs (*session, [&] (auto &fs) {
				return fs.ReadFile (path, (uint64_t) offset, buffer.data (), buffer.size ());
			});

			return ToByteArray (env, buffer.data (), read);
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsWrite (
		JNIEnv *env, jclass, jlong handle, jstring jpath, jlong offset, jbyteArray jdata)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return;

			std::string path = ToStdString (env, jpath);
			std::vector <uint8_t> data = ToByteVector (env, jdata);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			WithFs (*session, [&] (auto &fs) {
				fs.WriteFile (path, (uint64_t) offset, data.data (), data.size ());
			});
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsCreateFile (
		JNIEnv *env, jclass, jlong handle, jstring jpath)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return;

			std::string path = ToStdString (env, jpath);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			WithFs (*session, [&] (auto &fs) { fs.CreateFile (path); });
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsMkdir (
		JNIEnv *env, jclass, jlong handle, jstring jpath)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return;

			std::string path = ToStdString (env, jpath);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			WithFs (*session, [&] (auto &fs) { fs.CreateDirectory (path); });
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsDelete (
		JNIEnv *env, jclass, jlong handle, jstring jpath, jboolean recursive)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return;

			std::string path = ToStdString (env, jpath);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			WithFs (*session, [&] (auto &fs) { fs.Delete (path, recursive); });
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsRename (
		JNIEnv *env, jclass, jlong handle, jstring jfrom, jstring jto)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return;

			std::string from = ToStdString (env, jfrom);
			std::string to = ToStdString (env, jto);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			WithFs (*session, [&] (auto &fs) { fs.Rename (from, to); });
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsTruncate (
		JNIEnv *env, jclass, jlong handle, jstring jpath, jlong size)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return;

			std::string path = ToStdString (env, jpath);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			WithFs (*session, [&] (auto &fs) { fs.Truncate (path, (uint64_t) size); });
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jlong JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFsFreeSpace (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <Session> session = RequireMountedSession (env, handle);

			if (!session)
				return 0;

			std::lock_guard <std::mutex> lock (session->ioMutex);

			return (jlong) WithFs (*session, [] (auto &fs) { return fs.FreeBytes (); });
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return 0;
		}
	}
}
