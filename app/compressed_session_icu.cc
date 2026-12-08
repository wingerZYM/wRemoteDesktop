#include "remote_desktop/app/session_icu.h"

#include <cstddef>
#include <cstdint>

#include "base/i18n/icubridge/default_icu_locale.h"
#include "base/i18n/language_tag.h"
#include "base/memory/aligned_memory.h"
#include "base/no_destructor.h"
#include "build/build_config.h"
#include "third_party/brotli/include/brotli/decode.h"
#include "third_party/icu/source/common/unicode/uclean.h"
#include "third_party/icu/source/common/unicode/udata.h"
#include "third_party/icu/source/common/unicode/utrace.h"
#include "wrd_icu_size.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "base/win/resource_util.h"
#include "remote_desktop/app/win/app_ids.h"
#elif BUILDFLAG(IS_LINUX)
#include <memory>

#include "third_party/icu/source/i18n/unicode/timezone.h"  // nogncheck (Linux only)
#endif

namespace remote_desktop {

bool InitializeSessionIcu() {
#if BUILDFLAG(IS_WIN)
  void* resource = nullptr;
  size_t packed_size = 0;
  if (!base::win::GetResourceFromModule(GetModuleHandleW(nullptr),
                                        IDR_COMPRESSED_ICU, L"BINDATA",
                                        &resource, &packed_size)) {
    return false;
  }
  const auto* packed = static_cast<const uint8_t*>(resource);
#elif BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC)
  // Clang supports #embed as an extension in the project's C++ language mode.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++26-extensions"
  static constexpr uint8_t packed[] = {
#embed "wrd_icu.br"
  };
#pragma clang diagnostic pop
  constexpr size_t packed_size = sizeof(packed);
#endif

  // ICU retains this pointer for the lifetime of the session process.
  static base::NoDestructor<base::AlignedHeapArray<uint8_t>> data(
      base::AlignedUninit<uint8_t>(kWrdIcuDataSize, 16));
  size_t decoded_size = data->size();
  if (BrotliDecoderDecompress(packed_size, packed, &decoded_size, data->data()) !=
          BROTLI_DECODER_RESULT_SUCCESS ||
      decoded_size != data->size()) {
    return false;
  }

  UErrorCode error = U_ZERO_ERROR;
  udata_setCommonData(data->data(), &error);
  udata_setFileAccess(UDATA_ONLY_PACKAGES, &error);
  u_init(&error);
  if (U_FAILURE(error) ||
      base::i18n::GetDefaultIcuLocale() !=
          base::i18n::GetKnownLanguageTag("en-US")) {
    return false;
  }
#if BUILDFLAG(IS_LINUX)
  // Match base::i18n::InitializeICU()'s early Linux time zone initialization.
  std::unique_ptr<icu::TimeZone> zone(icu::TimeZone::createDefault());
#endif
  utrace_setLevel(UTRACE_VERBOSE);
  return true;
}

}  // namespace remote_desktop
