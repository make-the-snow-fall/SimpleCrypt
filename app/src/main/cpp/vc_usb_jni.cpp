/*
 JNI bridge that turns a Java UsbBlockDevice into a native RawBlockDevice, so a
 VeraCrypt volume can live on a USB mass storage device.

 The Java object owns the USB connection and implements the SCSI layer; this
 file only marshals sector reads and writes across the JNI boundary.
*/

#include "vc_vera_headers.h"

#include "vc_android_core.h"
#include "vc_jni_util.h"
#include "vc_raw_volume.h"
#include "vc_session.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

namespace
{
	// Largest number of sectors requested from Java in one call. This matches
	// UsbMassStorage.MAX_SECTORS_PER_COMMAND.
	const size_t kMaxSectorsPerCommand = 64;

	class EnvScope
	{
	public:
		explicit EnvScope (JavaVM *vm) : vm_ (vm), env_ (nullptr), attached_ (false)
		{
			if (vm_->GetEnv ((void **) &env_, JNI_VERSION_1_6) == JNI_EDETACHED)
			{
				if (vm_->AttachCurrentThread (&env_, nullptr) == JNI_OK)
					attached_ = true;
			}
		}

		~EnvScope ()
		{
			if (attached_)
				vm_->DetachCurrentThread ();
		}

		JNIEnv *Get () const { return env_; }

	private:
		JavaVM *vm_;
		JNIEnv *env_;
		bool attached_;
	};

	void ThrowIfJavaException (JNIEnv *env)
	{
		if (!env->ExceptionCheck ())
			return;

		env->ExceptionClear ();
		throw fat::Error ("the USB device reported an error");
	}

	class UsbJniBlockDevice : public vcandroid::RawBlockDevice
	{
	public:
		UsbJniBlockDevice (JNIEnv *env, jobject device)
			: device_ (env->NewGlobalRef (device)),
			  capacity_ (0),
			  sectorSize_ (0)
		{
			if (device_ == nullptr)
				throw fat::Error ("unable to reference the USB block device");

			env->GetJavaVM (&vm_);

			jclass deviceClass = env->GetObjectClass (device_);

			capacityMethod_ = env->GetMethodID (deviceClass, "capacity", "()J");
			sectorSizeMethod_ = env->GetMethodID (deviceClass, "sectorSize", "()I");
			readMethod_ = env->GetMethodID (deviceClass, "read", "(JI)[B");
			writeMethod_ = env->GetMethodID (deviceClass, "write", "(J[B)V");
			closeMethod_ = env->GetMethodID (deviceClass, "close", "()V");

			env->DeleteLocalRef (deviceClass);

			if (capacityMethod_ == nullptr || sectorSizeMethod_ == nullptr
				|| readMethod_ == nullptr || writeMethod_ == nullptr || closeMethod_ == nullptr)
			{
				throw fat::Error ("the USB block device does not implement the expected interface");
			}

			capacity_ = (uint64_t) env->CallLongMethod (device_, capacityMethod_);
			ThrowIfJavaException (env);

			sectorSize_ = (uint32_t) env->CallIntMethod (device_, sectorSizeMethod_);
			ThrowIfJavaException (env);

			if (sectorSize_ == 0 || capacity_ == 0)
				throw fat::Error ("the USB device reported an empty capacity");
		}

		virtual ~UsbJniBlockDevice ()
		{
			if (device_ == nullptr)
				return;

			EnvScope scope (vm_);
			JNIEnv *env = scope.Get ();

			if (env != nullptr)
			{
				env->CallVoidMethod (device_, closeMethod_);

				if (env->ExceptionCheck ())
					env->ExceptionClear ();

				env->DeleteGlobalRef (device_);
			}

			device_ = nullptr;
		}

		virtual uint64_t Size () const { return capacity_; }

		virtual uint32_t SectorSize () const { return sectorSize_; }

		virtual void Read (uint64_t offset, uint8_t *buffer, size_t length)
		{
			CheckAligned (offset, length);

			EnvScope scope (vm_);
			JNIEnv *env = scope.Get ();

			if (env == nullptr)
				throw fat::Error ("no JNI environment available for the USB device");

			uint64_t lba = offset / sectorSize_;
			size_t remaining = length;
			uint8_t *destination = buffer;

			while (remaining > 0)
			{
				size_t sectors = std::min (remaining / sectorSize_, kMaxSectorsPerCommand);

				jbyteArray chunk = (jbyteArray) env->CallObjectMethod (device_, readMethod_,
					(jlong) lba, (jint) sectors);

				ThrowIfJavaException (env);

				if (chunk == nullptr)
					throw fat::Error ("the USB device returned no data");

				jsize chunkLength = env->GetArrayLength (chunk);
				size_t expected = sectors * sectorSize_;

				if ((size_t) chunkLength != expected)
				{
					env->DeleteLocalRef (chunk);
					throw fat::Error ("the USB device returned an unexpected amount of data");
				}

				env->GetByteArrayRegion (chunk, 0, chunkLength, (jbyte *) destination);
				env->DeleteLocalRef (chunk);

				ThrowIfJavaException (env);

				lba += sectors;
				destination += expected;
				remaining -= expected;
			}
		}

		virtual void Write (uint64_t offset, const uint8_t *buffer, size_t length)
		{
			CheckAligned (offset, length);

			EnvScope scope (vm_);
			JNIEnv *env = scope.Get ();

			if (env == nullptr)
				throw fat::Error ("no JNI environment available for the USB device");

			uint64_t lba = offset / sectorSize_;
			size_t remaining = length;
			const uint8_t *source = buffer;

			while (remaining > 0)
			{
				size_t sectors = std::min (remaining / sectorSize_, kMaxSectorsPerCommand);
				size_t chunkLength = sectors * sectorSize_;

				jbyteArray chunk = env->NewByteArray ((jsize) chunkLength);

				if (chunk == nullptr)
					throw fat::Error ("unable to allocate the USB write buffer");

				env->SetByteArrayRegion (chunk, 0, (jsize) chunkLength, (const jbyte *) source);

				env->CallVoidMethod (device_, writeMethod_, (jlong) lba, chunk);
				env->DeleteLocalRef (chunk);

				ThrowIfJavaException (env);

				lba += sectors;
				source += chunkLength;
				remaining -= chunkLength;
			}
		}

	private:
		void CheckAligned (uint64_t offset, size_t length) const
		{
			if (offset % sectorSize_ != 0 || length % sectorSize_ != 0)
				throw fat::Error ("USB device access must be sector aligned");

			if (offset + length > capacity_)
				throw fat::Error ("access beyond the end of the USB device");
		}

		JavaVM *vm_;
		jobject device_;
		jmethodID capacityMethod_;
		jmethodID sectorSizeMethod_;
		jmethodID readMethod_;
		jmethodID writeMethod_;
		jmethodID closeMethod_;
		uint64_t capacity_;
		uint32_t sectorSize_;
	};
}

extern "C"
{
	JNIEXPORT jlong JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeOpenUsbVolume (
		JNIEnv *env, jclass, jobject blockDevice, jbyteArray jpassword, jint pim, jboolean useBackupHeader)
	{
		try
		{
			auto start = std::chrono::steady_clock::now ();

			VeraCrypt::InitAndroidCore ();

			std::vector <uint8_t> passwordBytes = vcandroid::ToByteVector (env, jpassword);

			std::shared_ptr <vcandroid::RawBlockDevice> rawDevice (new UsbJniBlockDevice (env, blockDevice));

			std::shared_ptr <vcandroid::RawVolume> rawVolume = vcandroid::RawVolume::Open (
				rawDevice, passwordBytes, pim, useBackupHeader);

			std::shared_ptr <vcandroid::Session> session (new vcandroid::Session ());
			session->rawVolume = rawVolume;
			session->path = "usb";
			session->device = std::shared_ptr <fat::BlockDevice> (
				new vcandroid::EncryptedVolumeBlockDevice (rawVolume));
			session->sectorSize = rawVolume->SectorSize ();
			session->dataSize = rawVolume->DataSize ();

			jlong handle = vcandroid::RegisterSession (session);

			auto elapsed = std::chrono::duration_cast <std::chrono::milliseconds> (
				std::chrono::steady_clock::now () - start).count ();

			VeraCrypt::LogTiming ("open-usb", (long long) elapsed,
				rawVolume->Info ().cipher, rawVolume->Info ().kdf);

			return handle;
		}
		catch (...)
		{
			vcandroid::ThrowFromCurrentException (env);
			return 0;
		}
	}
}
