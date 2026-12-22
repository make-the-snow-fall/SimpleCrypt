/*
 Helpers shared by the volume and filesystem JNI entry points.
*/

#ifndef VC_JNI_UTIL_H
#define VC_JNI_UTIL_H

#include <jni.h>

#include <cstdint>
#include <string>
#include <vector>

namespace vcandroid
{
	// Kept in sync with VeraCryptNative.ErrorCode on the Kotlin side.
	enum ErrorCode
	{
		kErrorGeneric = 1,
		kErrorWrongPassword = 2,
		kErrorNotAVolume = 3,
		kErrorIo = 4,
		kErrorUnsupported = 5,
		kErrorInvalidArgument = 6,
		kErrorNotMounted = 7,
		kErrorNotFound = 8,
		kErrorAlreadyExists = 9,
		kErrorNoSpace = 10,
		kErrorAborted = 11,
		kErrorNtfsDriverUnavailable = 13
	};

	// Throws io.github.make_the_snow_fall.snowvault.vc.VcException(int code, String message).
	void ThrowVcException (JNIEnv *env, int code, const std::string &message);

	// Re-throws the exception currently being handled as a VcException.
	void ThrowFromCurrentException (JNIEnv *env);

	std::string ToStdString (JNIEnv *env, jstring value);
	std::vector <uint8_t> ToByteVector (JNIEnv *env, jbyteArray value);
	jbyteArray ToByteArray (JNIEnv *env, const uint8_t *data, size_t length);
	std::vector <std::string> ToStringVector (JNIEnv *env, jobjectArray value);

	std::string JsonEscape (const std::string &value);
	std::string WideToUtf8 (const std::wstring &value);
	std::wstring Utf8ToWide (const std::string &value);
}

#endif // VC_JNI_UTIL_H
