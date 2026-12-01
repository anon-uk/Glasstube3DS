#pragma once
// Glasstube: YouTube timed-text caption parsing, pure C++ so it runs in the host tests (tests/host/test_timedtext.cpp).
//
// Formats:
//  - srv3: <p t="ms" d="ms">...</p>, the text either in <s ...>word</s> pieces or directly inside <p> (with <br/>)
//  - srv1 / legacy: <text start="seconds" dur="seconds">...</text>
// Numbers are parsed without exceptions (the app builds with -fno-exceptions, where std::stof aborts on bad input).
#include <cstdlib>
#include <string>
#include <vector>

namespace timedtext {

struct Piece {
	float start = 0; // seconds
	float end = 0;   // seconds
	std::string text;
};

inline bool parse_number(const std::string &s, double *out) {
	if (s.empty()) {
		return false;
	}
	char *end = nullptr;
	double v = strtod(s.c_str(), &end);
	if (end == s.c_str() || *end != '\0' || v != v) { // nothing parsed, trailing junk, NaN
		return false;
	}
	*out = v;
	return true;
}

// value of attribute `name` inside the tag text `tag` (e.g. `<p t="10" d="20">`), "" when absent
inline std::string attribute(const std::string &tag, const std::string &name) {
	size_t pos = 0;
	const std::string key = name + "=\"";
	while ((pos = tag.find(key, pos)) != std::string::npos) {
		if (pos == 0 || tag[pos - 1] == ' ' || tag[pos - 1] == '\t' || tag[pos - 1] == '\n') {
			size_t begin = pos + key.size();
			size_t end = tag.find('"', begin);
			return end == std::string::npos ? "" : tag.substr(begin, end - begin);
		}
		pos += key.size();
	}
	return "";
}

inline void decode_entities(std::string &text) {
	static const std::pair<const char *, const char *> entities[] = {
	    {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&#39;", "'"}, {"&apos;", "'"}};
	for (const auto &entity : entities) {
		std::string from = entity.first, to = entity.second;
		size_t pos = 0;
		while ((pos = text.find(from, pos)) != std::string::npos) {
			text.replace(pos, from.size(), to);
			pos += to.size();
		}
	}
}

// text of an element body: <br> becomes a line break, any other tag is dropped
inline std::string strip_tags(const std::string &body) {
	std::string res;
	for (size_t i = 0; i < body.size();) {
		if (body[i] == '<') {
			size_t close = body.find('>', i);
			if (close == std::string::npos) {
				break;
			}
			if (body.compare(i, 3, "<br") == 0) {
				res.push_back('\n');
			}
			i = close + 1;
		} else {
			res.push_back(body[i++]);
		}
	}
	return res;
}

// one element type: `open` is "<p " or "<text ", `close` is "</p>" / "</text>"; times in `unit` seconds per value
inline void parse_elements(const std::string &xml, const char *open, const char *close, const char *start_attr,
                           const char *dur_attr, double unit, std::vector<Piece> *out) {
	size_t pos = 0;
	const std::string open_s = open, close_s = close;
	while ((pos = xml.find(open_s, pos)) != std::string::npos) {
		size_t tag_end = xml.find('>', pos);
		if (tag_end == std::string::npos) {
			break;
		}
		std::string tag = xml.substr(pos, tag_end - pos + 1);
		size_t body_end = xml.find(close_s, tag_end + 1);
		if (body_end == std::string::npos) {
			break;
		}
		std::string body = xml.substr(tag_end + 1, body_end - tag_end - 1);
		pos = body_end + close_s.size();

		double start = 0, dur = 0;
		if (!parse_number(attribute(tag, start_attr), &start)) {
			continue;
		}
		if (!parse_number(attribute(tag, dur_attr), &dur)) {
			dur = 0;
		}
		std::string text;
		if (body.find("<s") != std::string::npos) { // srv3 word pieces
			size_t s_pos = 0;
			while ((s_pos = body.find("<s", s_pos)) != std::string::npos) {
				size_t s_open_end = body.find('>', s_pos);
				size_t s_end = s_open_end == std::string::npos ? std::string::npos : body.find("</s>", s_open_end);
				if (s_end == std::string::npos) {
					break;
				}
				text += body.substr(s_open_end + 1, s_end - s_open_end - 1);
				s_pos = s_end + 4;
			}
		} else {
			text = strip_tags(body);
		}
		decode_entities(text);
		bool blank = text.find_first_not_of(" \t\r\n") == std::string::npos;
		if (!blank) {
			Piece piece;
			piece.start = (float)(start * unit);
			piece.end = (float)((start + dur) * unit);
			piece.text = text;
			out->push_back(piece);
		}
	}
}

inline std::vector<Piece> parse(const std::string &xml) {
	std::vector<Piece> res;
	parse_elements(xml, "<p ", "</p>", "t", "d", 0.001, &res);
	if (res.empty()) {
		parse_elements(xml, "<text ", "</text>", "start", "dur", 1.0, &res);
	}
	return res;
}

} // namespace timedtext
