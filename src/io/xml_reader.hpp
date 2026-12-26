#pragma once

// xml_reader.hpp — steps through the XML files of an Excel workbook.  No more
// than those need: no DTD, and names come without their prefix (x:row is row).

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

#include "core/utf8.hpp"

namespace spectra
{

class XmlReader
{
   public:
    enum class Event : uint8_t
    {
        Open,    // <name>, and <name/>, which a Close follows
        Close,   // </name>
        Text,
        End,   // of the file, also when it is damaged
    };

    explicit XmlReader(std::string_view xml) : xml_(xml) {}

    Event next()
    {
        if (closes_)
        {
            closes_ = false;
            return Event::Close;
        }
        while (pos_ < xml_.size())
        {
            if (xml_[pos_] != '<')
            {
                const size_t end = std::min(xml_.find('<', pos_), xml_.size());
                text_            = xml_.substr(pos_, end - pos_);
                raw_             = false;
                pos_             = end;
                return Event::Text;
            }
            const std::string_view rest = xml_.substr(pos_);
            if (rest.starts_with("<![CDATA["))
            {
                const size_t end = std::min(rest.find("]]>"), rest.size());
                text_            = rest.substr(9, end - 9);
                raw_             = true;
                pos_ += std::min(end + 3, rest.size());
                return Event::Text;
            }
            if (rest.starts_with("<!--"))
            {
                pos_ += std::min(rest.find("-->", 4), rest.size() - 3) + 3;
                continue;
            }
            const size_t end = tag_end(rest);
            if (end == std::string_view::npos)
                break;
            std::string_view tag = rest.substr(1, end - 1);
            pos_ += end + 1;
            if (tag.empty() || tag.front() == '?' || tag.front() == '!')
                continue;
            const bool close = tag.front() == '/';
            if (close)
                tag.remove_prefix(1);
            else if (tag.ends_with('/'))
            {
                tag.remove_suffix(1);
                closes_ = true;
            }
            const size_t name = std::min(tag.find_first_of(" \t\r\n"), tag.size());
            name_             = tag.substr(0, name);
            name_.remove_prefix(name_.find(':') + 1);   // npos + 1 is 0
            attributes_ = tag.substr(name);
            return close ? Event::Close : Event::Open;
        }
        pos_ = xml_.size();
        return Event::End;
    }

    std::string_view name() const { return name_; }

    // An attribute of the tag, "" without it.
    std::string attribute(std::string_view name) const
    {
        std::string_view rest = attributes_;
        while (true)
        {
            const size_t equals = rest.find('=');
            if (equals == std::string_view::npos)
                return "";
            std::string_view key = rest.substr(0, equals);
            key.remove_prefix(std::min(key.find_first_not_of(" \t\r\n"), key.size()));
            key               = key.substr(0, key.find_first_of(" \t\r\n"));
            const size_t open = rest.find_first_of("\"'", equals);
            if (open == std::string_view::npos)
                return "";
            const size_t close = rest.find(rest[open], open + 1);
            if (close == std::string_view::npos)
                return "";
            if (key.substr(key.find(':') + 1) == name)
                return decode(rest.substr(open + 1, close - open - 1));
            rest.remove_prefix(close + 1);
        }
    }

    void append_text(std::string& out) const
    {
        if (raw_ || text_.find('&') == std::string_view::npos)
            out += text_;
        else
            out += decode(text_);
    }

    double done() const
    {
        return xml_.empty() ? 1.0 : static_cast<double>(pos_) / static_cast<double>(xml_.size());
    }

   private:
    // The '>' of a tag, not one in an attribute.
    static size_t tag_end(std::string_view tag)
    {
        for (size_t i = 1; i < tag.size(); ++i)
        {
            if (tag[i] == '>')
                return i;
            if (tag[i] == '"' || tag[i] == '\'')
            {
                i = tag.find(tag[i], i + 1);
                if (i == std::string_view::npos)
                    break;
            }
        }
        return std::string_view::npos;
    }

    // &lt; and &#176; as the characters they stand for.
    static std::string decode(std::string_view text)
    {
        std::string out;
        while (true)
        {
            const size_t at  = text.find('&');
            const size_t end = at == std::string_view::npos ? at : text.find(';', at);
            out += text.substr(0, end == std::string_view::npos ? end : at);
            if (end == std::string_view::npos)
                return out;
            const std::string_view name = text.substr(at + 1, end - at - 1);
            text.remove_prefix(end + 1);
            if (name == "lt")
                out += '<';
            else if (name == "gt")
                out += '>';
            else if (name == "amp")
                out += '&';
            else if (name == "quot")
                out += '"';
            else if (name == "apos")
                out += '\'';
            else if (name.starts_with('#'))
                utf8_append(out, code_point(name.substr(1)));
        }
    }

    static uint32_t code_point(std::string_view digits)
    {
        const bool hex = digits.starts_with('x');
        uint32_t   cp  = 0;
        for (const char c : digits.substr(hex ? 1 : 0))
        {
            const uint32_t d = c >= '0' && c <= '9'   ? static_cast<uint32_t>(c - '0')
                               : c >= 'a' && c <= 'f' ? static_cast<uint32_t>(c - 'a' + 10)
                               : c >= 'A' && c <= 'F' ? static_cast<uint32_t>(c - 'A' + 10)
                                                      : 16;
            if (d >= (hex ? 16u : 10u) || cp > 0x10FFFF)
                return 0xFFFD;
            cp = cp * (hex ? 16 : 10) + d;
        }
        return cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000) ? 0xFFFD : cp;
    }

    std::string_view xml_;
    size_t           pos_ = 0;
    std::string_view name_;
    std::string_view attributes_;
    std::string_view text_;
    bool             raw_    = false;   // the text is CDATA
    bool             closes_ = false;
};

}   // namespace spectra
