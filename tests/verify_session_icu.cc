#include <cstdio>
#include <string>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/i18n/break_iterator.h"
#include "base/i18n/icu_string_conversions.h"
#include "base/i18n/message_formatter.h"
#include "remote_desktop/app/session_icu.h"
#include "third_party/icu/source/i18n/unicode/ucol.h"
#include "url/gurl.h"

int main() {
  base::AtExitManager at_exit;
  CHECK(remote_desktop::InitializeSessionIcu());
  CHECK(GURL("https://bücher.example/").host_piece() ==
        "xn--bcher-kva.example");

  using base::i18n::MessageFormatter;
  CHECK(MessageFormatter::FormatWithNumberedArgs(
            u"允许 {0} 查看桌面", "Viewer") == u"允许 Viewer 查看桌面");

  using base::i18n::BreakIterator;
  BreakIterator characters(u"中e\u0301", BreakIterator::BREAK_CHARACTER);
  CHECK(characters.Init());
  CHECK(characters.Advance() && characters.GetString() == u"中");
  CHECK(characters.Advance() && characters.GetString() == u"e\u0301");
  CHECK(!characters.Advance());

  std::u16string decoded;
  CHECK(base::CodepageToUTF16("\x82\xa0", "Shift_JIS",
                              base::OnStringConversionError::FAIL, &decoded));
  CHECK(decoded == u"あ");

  // Pinyin orders these characters differently from ICU's root collation.
  UErrorCode status = U_ZERO_ERROR;
  UCollator* pinyin = ucol_open("zh@collation=pinyin", &status);
  CHECK(U_SUCCESS(status) && pinyin);
  CHECK(ucol_strcoll(pinyin, u"阿", 1, u"八", 1) == UCOL_LESS);
  ucol_close(pinyin);
  std::puts(
      "PASS session ICU: IDNA, message formatting, grapheme boundaries, "
      "Shift_JIS and Chinese pinyin collation");
}
