/*
 Single include point for the VeraCrypt headers used by the Android glue.

 VeraCrypt's Platform/PlatformBase.h defines `nullptr` as 0 and
 Platform/SharedPtr.h defines `shared_ptr`, `make_shared` and `move_ptr` as
 macros (they expand to the std:: versions). Those macros would mangle our own
 code - `std::shared_ptr` would become `std::std::shared_ptr` - so every glue
 file includes this header first and then uses plain C++ again.

 Include order matters: this header must come before any of our own headers
 that use std::shared_ptr or nullptr.
*/

#ifndef VC_VERA_HEADERS_H
#define VC_VERA_HEADERS_H

#include "Platform/Platform.h"
#include "Platform/StringConverter.h"
#include "Platform/SystemException.h"

#include "Volume/Volume.h"
#include "Volume/VolumeHeader.h"
#include "Volume/VolumeLayout.h"
#include "Volume/VolumeInfo.h"
#include "Volume/VolumePassword.h"
#include "Volume/VolumeException.h"
#include "Volume/EncryptionAlgorithm.h"
#include "Volume/EncryptionMode.h"
#include "Volume/EncryptionTest.h"
#include "Volume/Keyfile.h"
#include "Volume/Pkcs5Kdf.h"
#include "Volume/Version.h"

#include "Core/Core.h"
#include "Core/CoreBase.h"
#include "Core/FatFormatter.h"
#include "Core/RandomNumberGenerator.h"
#include "Core/VolumeCreator.h"

// Undo the VeraCrypt macros so the glue code can use normal C++.
#undef shared_ptr
#undef make_shared
#undef move_ptr
#undef nullptr

#endif // VC_VERA_HEADERS_H
