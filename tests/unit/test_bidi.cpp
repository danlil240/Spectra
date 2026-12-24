// Text with right-to-left letters in the order it is drawn.

#include <gtest/gtest.h>
#include <string>

#include "core/bidi.hpp"

using spectra::has_rtl;
using spectra::visual_order;

TEST(Bidi, OtherTextIsUnchanged)
{
    for (const char* text : {"",
                             "speed (m/s)",
                             "\xc2\xb5 = 5 \xc2\xb0"
                             "C",
                             "\xe6\xb8\xa9\xe5\xba\xa6 1"})
    {
        EXPECT_FALSE(has_rtl(text)) << text;
        EXPECT_EQ(visual_order(text), text);
        std::string buffer;
        EXPECT_EQ(visual_order(text, buffer).data(), std::string_view(text).data()) << "no copy";
    }
    const std::string broken = "\xff\xd7";   // not UTF-8
    EXPECT_EQ(visual_order(broken), broken);
}

TEST(Bidi, HebrewReadsFromTheRight)
{
    EXPECT_TRUE(has_rtl("שלום"));
    EXPECT_EQ(visual_order("שלום"), "םולש");
    EXPECT_EQ(visual_order("שלום עולם"), "םלוע םולש");
    EXPECT_EQ(visual_order("a\nשלום"), "a\nםולש");
}

TEST(Bidi, NumbersAndLatinWordsKeepTheirOrder)
{
    EXPECT_EQ(visual_order("ניסוי 12.5"), "12.5 יוסינ");
    EXPECT_EQ(visual_order("ערך -5%"), "-5% ךרע");
    EXPECT_EQ(visual_order("ניסוי abc 12"), "abc 12 יוסינ");
    EXPECT_EQ(visual_order("בין 10 ל 20"), "20 ל 10 ןיב");
}

TEST(Bidi, BracketsFollowTheText)
{
    EXPECT_EQ(visual_order("מהירות (m/s)"), "(m/s) תוריהמ");
    EXPECT_EQ(visual_order("(מהירות)"), "(תוריהמ)");
}

TEST(Bidi, ALatinLineKeepsItsDirection)
{
    EXPECT_EQ(visual_order("Opened שלום.csv"), "Opened םולש.csv");
    EXPECT_EQ(visual_order("C:/נתונים/קובץ.csv"), "C:/ץבוק/םינותנ.csv");
    // A file name that starts with a Hebrew letter is a Hebrew line.
    EXPECT_EQ(visual_order("שלום.csv"), "csv.םולש");
}

TEST(Bidi, VowelPointsStayOnTheirLetter)
{
    // shin + qamats, lamed
    EXPECT_EQ(visual_order("\xd7\xa9\xd6\xb8\xd7\x9c"), "\xd7\x9c\xd7\xa9\xd6\xb8");
}
