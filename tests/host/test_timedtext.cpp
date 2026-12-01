// Host check for source/youtube_parser/timedtext.hpp.
// Build: c++ -std=c++17 -Isource tests/host/test_timedtext.cpp -o /tmp/t && /tmp/t
#include "youtube_parser/timedtext.hpp"
#include <cmath>
#include <cstdio>

static int fails = 0;
#define CHECK(c, msg)                                                                                                  \
	do {                                                                                                               \
		if (!(c)) {                                                                                                    \
			printf("FAIL %s\n", msg);                                                                                  \
			fails++;                                                                                                   \
		}                                                                                                              \
	} while (0)
static bool near(float a, float b) { return std::fabs(a - b) < 1e-4; }

int main() {
	{ // srv3 with word pieces and entities
		auto r = timedtext::parse(R"(<timedtext><body><p t="1500" d="2000" w="1"><s ac="0">Hello</s><s t="300"> &amp; bye</s></p></body></timedtext>)");
		CHECK(r.size() == 1, "srv3 <s>: one piece");
		CHECK(r.size() == 1 && r[0].text == "Hello & bye", "srv3 <s>: text");
		CHECK(r.size() == 1 && near(r[0].start, 1.5f) && near(r[0].end, 3.5f), "srv3 <s>: times");
	}
	{ // srv3 without <s>, with <br/>
		auto r = timedtext::parse(R"(<p t="0" d="1000">line one<br/>line two</p><p t="1000" d="500">  </p>)");
		CHECK(r.size() == 1, "plain <p>: blank piece dropped");
		CHECK(r.size() == 1 && r[0].text == "line one\nline two", "plain <p>: text with line break");
	}
	{ // legacy <text>, seconds
		auto r = timedtext::parse(R"(<transcript><text start="2.5" dur="1.25">It&#39;s fine</text></transcript>)");
		CHECK(r.size() == 1 && r[0].text == "It's fine", "legacy <text>: text");
		CHECK(r.size() == 1 && near(r[0].start, 2.5f) && near(r[0].end, 3.75f), "legacy <text>: times");
	}
	{ // malformed numbers and truncation never crash; bad start skips the piece, bad duration is 0
		auto r = timedtext::parse(R"(<p t="abc" d="10">x</p><p t="10" d="zz">y</p><p t="5" d="5">unterminated)");
		CHECK(r.size() == 1 && r[0].text == "y" && near(r[0].end, r[0].start), "malformed numbers");
		CHECK(timedtext::parse("").empty() && timedtext::parse("<p ").empty() && timedtext::parse("<p t=\"1\"").empty(),
		      "truncated input");
	}
	{ // attribute lookup does not match a longer name ("dt" for "t")
		CHECK(timedtext::attribute(R"(<p dt="9" t="4">)", "t") == "4", "attribute name boundary");
	}
	printf(fails ? "SOME FAILED\n" : "ALL PASS\n");
	return fails ? 1 : 0;
}
