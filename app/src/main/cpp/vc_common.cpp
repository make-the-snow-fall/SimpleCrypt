#include "vc_vera_headers.h"

#include "vc_jni_util.h"
#include "vc_session.h"

#include <cstring>
#include <map>

namespace vcandroid
{
	namespace
	{
		std::mutex g_sessionMutex;
		std::map <jlong, std::shared_ptr <Session> > g_sessions;
		jlong g_nextSessionHandle = 1;

		std::mutex g_taskMutex;
		std::map <jlong, std::shared_ptr <CreationTask> > g_tasks;
		jlong g_nextTaskHandle = 1;

		// Block device over the decrypted data area of a VeraCrypt volume. All
		// accesses are aligned to the volume sector size because
		// Volume::ReadSectors/WriteSectors require it.
		class VolumeBlockDevice : public fat::BlockDevice
		{
		public:
			explicit VolumeBlockDevice (const std::shared_ptr <VeraCrypt::Volume> &volume)
				: volume_ (volume)
			{
			}

			virtual uint64_t Size () const
			{
				return volume_->GetSize ();
			}

			virtual void Read (uint64_t offset, void *buffer, size_t length)
			{
				if (length == 0)
					return;

				size_t sectorSize = volume_->GetSectorSize ();
				uint64_t start = (offset / sectorSize) * sectorSize;
				uint64_t end = ((offset + length + sectorSize - 1) / sectorSize) * sectorSize;

				if (offset + length > volume_->GetSize ())
					throw fat::Error ("read beyond the end of the volume data area");

				VeraCrypt::Buffer aligned ((size_t) (end - start));
				volume_->ReadSectors (aligned, start);

				memcpy (buffer, aligned.Ptr () + (offset - start), length);
			}

			virtual void Write (uint64_t offset, const void *buffer, size_t length)
			{
				if (IsVolumeReadOnly ())
					throw fat::Error ("the volume is opened read-only");

				if (length == 0)
					return;

				size_t sectorSize = volume_->GetSectorSize ();
				uint64_t start = (offset / sectorSize) * sectorSize;
				uint64_t end = ((offset + length + sectorSize - 1) / sectorSize) * sectorSize;

				if (offset + length > volume_->GetSize ())
					throw fat::Error ("write beyond the end of the volume data area");

				size_t alignedLength = (size_t) (end - start);
				VeraCrypt::Buffer aligned (alignedLength);

				bool partial = (offset != start) || (length != alignedLength);

				if (partial)
					volume_->ReadSectors (aligned, start);
				else
					aligned.Zero ();

				memcpy (aligned.Ptr () + (offset - start), buffer, length);

				volume_->WriteSectors (VeraCrypt::ConstBufferPtr (aligned), start);
			}

		private:
			std::shared_ptr <VeraCrypt::Volume> volume_;
		};
	}

	std::shared_ptr <fat::BlockDevice> CreateVolumeBlockDevice (
		const std::shared_ptr <VeraCrypt::Volume> &volume)
	{
		return std::shared_ptr <fat::BlockDevice> (new VolumeBlockDevice (volume));
	}

	// --- registries -----------------------------------------------------------

	jlong RegisterSession (const std::shared_ptr <Session> &session)
	{
		std::lock_guard <std::mutex> lock (g_sessionMutex);

		jlong handle = g_nextSessionHandle++;
		g_sessions[handle] = session;

		return handle;
	}

	std::shared_ptr <Session> FindSession (jlong handle)
	{
		std::lock_guard <std::mutex> lock (g_sessionMutex);

		std::map <jlong, std::shared_ptr <Session> >::iterator it = g_sessions.find (handle);

		if (it == g_sessions.end ())
			return std::shared_ptr <Session> ();

		return it->second;
	}

	void RemoveSession (jlong handle)
	{
		std::lock_guard <std::mutex> lock (g_sessionMutex);
		g_sessions.erase (handle);
	}

	jlong RegisterCreationTask (const std::shared_ptr <CreationTask> &task)
	{
		std::lock_guard <std::mutex> lock (g_taskMutex);

		jlong handle = g_nextTaskHandle++;
		g_tasks[handle] = task;

		return handle;
	}

	std::shared_ptr <CreationTask> FindCreationTask (jlong handle)
	{
		std::lock_guard <std::mutex> lock (g_taskMutex);

		std::map <jlong, std::shared_ptr <CreationTask> >::iterator it = g_tasks.find (handle);

		if (it == g_tasks.end ())
			return std::shared_ptr <CreationTask> ();

		return it->second;
	}

	void RemoveCreationTask (jlong handle)
	{
		std::lock_guard <std::mutex> lock (g_taskMutex);
		g_tasks.erase (handle);
	}

	// --- JNI helpers ----------------------------------------------------------

	void ThrowVcException (JNIEnv *env, int code, const std::string &message)
	{
		if (env->ExceptionCheck ())
			return;

		jclass exceptionClass = env->FindClass ("io/github/make_the_snow_fall/snowvault/vc/VcException");

		if (exceptionClass == nullptr)
		{
			env->ExceptionClear ();
			jclass fallback = env->FindClass ("java/io/IOException");

			if (fallback != nullptr)
				env->ThrowNew (fallback, message.c_str ());

			return;
		}

		jmethodID constructor = env->GetMethodID (exceptionClass, "<init>", "(ILjava/lang/String;)V");

		if (constructor == nullptr)
		{
			env->ExceptionClear ();
			env->ThrowNew (exceptionClass, message.c_str ());
			return;
		}

		jstring javaMessage = env->NewStringUTF (message.c_str ());
		jobject exception = env->NewObject (exceptionClass, constructor, (jint) code, javaMessage);

		if (exception != nullptr)
			env->Throw ((jthrowable) exception);

		env->DeleteLocalRef (javaMessage);
		env->DeleteLocalRef (exceptionClass);
	}

	void ThrowFromCurrentException (JNIEnv *env)
	{
		try
		{
			throw;
		}
		catch (VeraCrypt::PasswordException &e)
		{
			ThrowVcException (env, kErrorWrongPassword, e.what ());
		}
		catch (VeraCrypt::ParameterIncorrect &e)
		{
			ThrowVcException (env, kErrorInvalidArgument, e.what ());
		}
		catch (VeraCrypt::NotApplicable &e)
		{
			ThrowVcException (env, kErrorUnsupported, e.what ());
		}
		catch (VeraCrypt::NotImplemented &e)
		{
			ThrowVcException (env, kErrorUnsupported, e.what ());
		}
		catch (VeraCrypt::SystemException &e)
		{
			ThrowVcException (env, kErrorIo, e.what ());
		}
		catch (fat::Error &e)
		{
			std::string message = e.what ();
			int code = kErrorGeneric;

			if (message.find ("not found") != std::string::npos)
				code = kErrorNotFound;
			else if (message.find ("already exists") != std::string::npos)
				code = kErrorAlreadyExists;
			else if (message.find ("no free space") != std::string::npos)
				code = kErrorNoSpace;
			else if (message.find ("not mounted") != std::string::npos)
				code = kErrorNotMounted;
			else if (message.find ("beyond the end") != std::string::npos)
				code = kErrorIo;

			ThrowVcException (env, code, message);
		}
		catch (VeraCrypt::Exception &e)
		{
			ThrowVcException (env, kErrorGeneric, e.what ());
		}
		catch (std::exception &e)
		{
			ThrowVcException (env, kErrorGeneric, e.what ());
		}
		catch (...)
		{
			ThrowVcException (env, kErrorGeneric, "unknown native error");
		}
	}

	std::string ToStdString (JNIEnv *env, jstring value)
	{
		if (value == nullptr)
			return std::string ();

		const char *chars = env->GetStringUTFChars (value, nullptr);

		if (chars == nullptr)
			return std::string ();

		std::string result (chars);
		env->ReleaseStringUTFChars (value, chars);

		return result;
	}

	std::vector <uint8_t> ToByteVector (JNIEnv *env, jbyteArray value)
	{
		std::vector <uint8_t> result;

		if (value == nullptr)
			return result;

		jsize length = env->GetArrayLength (value);
		result.resize ((size_t) length);

		if (length > 0)
			env->GetByteArrayRegion (value, 0, length, (jbyte *) result.data ());

		return result;
	}

	jbyteArray ToByteArray (JNIEnv *env, const uint8_t *data, size_t length)
	{
		jbyteArray array = env->NewByteArray ((jsize) length);

		if (array != nullptr && length > 0)
			env->SetByteArrayRegion (array, 0, (jsize) length, (const jbyte *) data);

		return array;
	}

	std::vector <std::string> ToStringVector (JNIEnv *env, jobjectArray value)
	{
		std::vector <std::string> result;

		if (value == nullptr)
			return result;

		jsize count = env->GetArrayLength (value);

		for (jsize i = 0; i < count; i++)
		{
			jstring element = (jstring) env->GetObjectArrayElement (value, i);
			result.push_back (ToStdString (env, element));

			if (element != nullptr)
				env->DeleteLocalRef (element);
		}

		return result;
	}

	std::string JsonEscape (const std::string &value)
	{
		std::string result;
		result.reserve (value.size () + 8);

		for (size_t i = 0; i < value.size (); i++)
		{
			unsigned char c = (unsigned char) value[i];

			switch (c)
			{
			case '"': result += "\\\""; break;
			case '\\': result += "\\\\"; break;
			case '\b': result += "\\b"; break;
			case '\f': result += "\\f"; break;
			case '\n': result += "\\n"; break;
			case '\r': result += "\\r"; break;
			case '\t': result += "\\t"; break;
			default:
				if (c < 0x20)
				{
					char buffer[8];
					snprintf (buffer, sizeof (buffer), "\\u%04x", c);
					result += buffer;
				}
				else
				{
					result.push_back ((char) c);
				}
			}
		}

		return result;
	}

	std::string WideToUtf8 (const std::wstring &value)
	{
		try
		{
			return VeraCrypt::StringConverter::ToSingle (value);
		}
		catch (...)
		{
			std::string result;

			for (size_t i = 0; i < value.size (); i++)
				result.push_back ((char) (value[i] & 0x7F));

			return result;
		}
	}

	std::wstring Utf8ToWide (const std::string &value)
	{
		try
		{
			return VeraCrypt::StringConverter::ToWide (value);
		}
		catch (...)
		{
			std::wstring result;

			for (size_t i = 0; i < value.size (); i++)
				result.push_back ((wchar_t) (unsigned char) value[i]);

			return result;
		}
	}
}
