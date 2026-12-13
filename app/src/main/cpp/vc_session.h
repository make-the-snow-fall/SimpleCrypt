/*
 Session registry shared by the volume and filesystem JNI entry points.

 A session owns one opened VeraCrypt volume and, once requested, the FAT view
 of its data area. Handles are opaque longs handed out to Kotlin.
*/

#ifndef VC_SESSION_H
#define VC_SESSION_H

#include <jni.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "exfat_fs.h"
#include "fat_fs.h"
#include "vc_raw_volume.h"

// Forward declarations: the full VeraCrypt headers must only be pulled in
// through vc_vera_headers.h so that the shared_ptr/nullptr macros are undone
// before our own code is compiled.
namespace VeraCrypt
{
	class Volume;
	class VolumeCreator;
	struct VolumeCreationOptions;
}

namespace vcandroid
{
	struct Session
	{
		// Container file path: set when the volume is opened through
		// VeraCrypt::Volume. Null for raw block devices such as USB storage.
		std::shared_ptr <VeraCrypt::Volume> volume;

		// Raw backend: set when the volume sits on a block device.
		std::shared_ptr <RawVolume> rawVolume;

		// Decrypted data area, shared by both paths.
		std::shared_ptr <fat::BlockDevice> device;

		uint32_t sectorSize;
		uint64_t dataSize;

		std::string path;
		std::mutex ioMutex;

		// Exactly one of these is set once the data area has been mounted: the
		// OEM name in the boot sector decides which implementation is used.
		std::shared_ptr <fat::FatFs> fs;
		std::shared_ptr <fat::ExFatFs> exfatFs;

		Session () : sectorSize (0), dataSize (0) { }
	};

	struct CreationTask
	{
		std::shared_ptr <VeraCrypt::VolumeCreator> creator;
		std::shared_ptr <VeraCrypt::VolumeCreationOptions> options;
		std::thread thread;
		std::mutex mutex;
		bool finished;
		int errorCode;
		std::string errorMessage;

		CreationTask () : finished (false), errorCode (0) { }
	};

	jlong RegisterSession (const std::shared_ptr <Session> &session);
	std::shared_ptr <Session> FindSession (jlong handle);
	void RemoveSession (jlong handle);

	// Block device backed by the decrypted data area of an opened volume.
	std::shared_ptr <fat::BlockDevice> CreateVolumeBlockDevice (
		const std::shared_ptr <VeraCrypt::Volume> &volume);

	jlong RegisterCreationTask (const std::shared_ptr <CreationTask> &task);
	std::shared_ptr <CreationTask> FindCreationTask (jlong handle);
	void RemoveCreationTask (jlong handle);
}

#endif // VC_SESSION_H
