#include <cstdio>
#include <string>

#include "base/at_exit.h"
#include "base/i18n/break_iterator.h"
#include "base/i18n/icu_string_conversions.h"
#include "base/i18n/message_formatter.h"
#include "remote_desktop/app/session_icu.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/icu/source/i18n/unicode/ucol.h"
#include "url/gurl.h"

TEST(SessionIcuTest, EmbeddedLocaleData) {
  base::AtExitManager at_exit;
  ASSERT_TRUE(remote_desktop::InitializeSessionIcu());
  ASSERT_TRUE(GURL("https://bücher.example/").host_piece() ==
              "xn--bcher-kva.example");

  using base::i18n::MessageFormatter;
  ASSERT_TRUE(MessageFormatter::FormatWithNumberedArgs(
                  u"允许 {0} 查看桌面", "Viewer") == u"允许 Viewer 查看桌面");

  using base::i18n::BreakIterator;
  BreakIterator characters(u"中e\u0301", BreakIterator::BREAK_CHARACTER);
  ASSERT_TRUE(characters.Init());
  ASSERT_TRUE(characters.Advance() && characters.GetString() == u"中");
  ASSERT_TRUE(characters.Advance() && characters.GetString() == u"e\u0301");
  ASSERT_TRUE(!characters.Advance());

  std::u16string decoded;
  ASSERT_TRUE(base::CodepageToUTF16(
      "\x82\xa0", "Shift_JIS", base::OnStringConversionError::FAIL, &decoded));
  ASSERT_TRUE(decoded == u"あ");

  // Pinyin orders these characters differently from ICU's root collation.
  UErrorCode status = U_ZERO_ERROR;
  UCollator* pinyin = ucol_open("zh@collation=pinyin", &status);
  ASSERT_TRUE(U_SUCCESS(status) && pinyin);
  ASSERT_TRUE(ucol_strcoll(pinyin, u"阿", 1, u"八", 1) == UCOL_LESS);
  ucol_close(pinyin);
}
