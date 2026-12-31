/*
	InfoTree_n64.cpp: the N64's InfoTree (see InfoTree.h): the tree itself,
	plain C conversions, and a small XML and INI reader and writer in place of
	Boost.PropertyTree's. They follow Boost's layout of the data, so the rest of
	Aleph One reads the trees as before: element children by name (looked up
	without regard to case), attributes under "<xmlattr>", comments as
	"<xmlcomment>" children, an element's text (whitespace kept, entities
	decoded) as its data; INI sections as children, their keys as children of
	those.

	Licensed like Aleph One: GPL v3 or later.
*/
#ifdef A1_N64

#include "InfoTree.h"
#include <cstring>
#include <cctype>
#include <cerrno>
#include <vector>

/* ------------------------------------------------------------------ the tree */

bool InfoTree::keys_equal(const std::string& a, const std::string& b)
{
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++)
		if (tolower((unsigned char) a[i]) != tolower((unsigned char) b[i])) return false;
	return true;
}

size_t InfoTree::count(const std::string& key) const
{
	size_t n = 0;
	for (const value_type& v : m_children) if (keys_equal(v.first, key)) n++;
	return n;
}

InfoTree::const_assoc_iterator InfoTree::find(const std::string& key) const
{
	for (const_iterator it = m_children.begin(); it != m_children.end(); ++it)
		if (keys_equal(it->first, key)) return it;
	return m_children.end();
}

InfoTree::assoc_iterator InfoTree::find(const std::string& key)
{
	for (iterator it = m_children.begin(); it != m_children.end(); ++it)
		if (keys_equal(it->first, key)) return it;
	return m_children.end();
}

size_t InfoTree::erase(const std::string& key)
{
	size_t n = 0;
	for (iterator it = m_children.begin(); it != m_children.end(); )
		if (keys_equal(it->first, key)) { it = m_children.erase(it); n++; }
		else ++it;
	return n;
}

const InfoTree *InfoTree::find_child_1(const std::string& key) const
{
	for (const value_type& v : m_children) if (keys_equal(v.first, key)) return &v.second;
	return nullptr;
}

const InfoTree *InfoTree::find_child(const std::string& path) const
{
	const InfoTree *t = this;
	size_t start = 0;
	while (t) {
		const size_t dot = path.find('.', start);
		const std::string seg = path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
		t = t->find_child_1(seg);
		if (dot == std::string::npos) break;
		start = dot + 1;
	}
	return t;
}

InfoTree *InfoTree::walk(const std::string& path, bool create)
{
	InfoTree *t = this;
	size_t start = 0;
	for (;;) {
		const size_t dot = path.find('.', start);
		const std::string seg = path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
		iterator it = t->find(seg);
		if (it == t->m_children.end()) {
			if (!create) return nullptr;
			it = t->push_back(value_type(seg, InfoTree()));
		}
		t = &it->second;
		if (dot == std::string::npos) return t;
		start = dot + 1;
	}
}

const InfoTree& InfoTree::get_child(const std::string& path) const
{
	const InfoTree *t = find_child(path);
	if (!t) throw path_error("No such node (" + path + ")");
	return *t;
}

InfoTree& InfoTree::get_child(const std::string& path)
{
	InfoTree *t = walk(path, false);
	if (!t) throw path_error("No such node (" + path + ")");
	return *t;
}

// the parent of the path's last part, and that part's name
static InfoTree *split_last(InfoTree *root, const std::string& path, std::string& last, InfoTree *(*walk)(InfoTree *, const std::string&))
{
	const size_t dot = path.rfind('.');
	if (dot == std::string::npos) { last = path; return root; }
	last = path.substr(dot + 1);
	return walk(root, path.substr(0, dot));
}

InfoTree& InfoTree::put_child(const std::string& path, const InfoTree& value)
{
	std::string last;
	InfoTree *parent = split_last(this, path, last, [](InfoTree *r, const std::string& p) { return r->walk(p, true); });
	iterator it = parent->find(last);
	if (it != parent->m_children.end()) { it->second = value; return it->second; }
	return parent->push_back(value_type(last, value))->second;
}

InfoTree& InfoTree::add_child(const std::string& path, const InfoTree& value)
{
	std::string last;
	InfoTree *parent = split_last(this, path, last, [](InfoTree *r, const std::string& p) { return r->walk(p, true); });
	return parent->push_back(value_type(last, value))->second;
}

/* ------------------------------------------------------------- conversions */

static void trim_bounds(const std::string& s, size_t& a, size_t& b)
{
	a = 0; b = s.size();
	while (a < b && isspace((unsigned char) s[a])) a++;
	while (b > a && isspace((unsigned char) s[b - 1])) b--;
}

bool InfoTree::parse_ll(const std::string& s, long long& v)
{
	size_t a, b; trim_bounds(s, a, b);
	if (a == b) return false;
	const std::string t = s.substr(a, b - a);
	char *end = nullptr;
	errno = 0;
	v = strtoll(t.c_str(), &end, 10);
	return errno == 0 && end && *end == 0;
}

bool InfoTree::parse_double(const std::string& s, double& v)
{
	size_t a, b; trim_bounds(s, a, b);
	if (a == b) return false;
	const std::string t = s.substr(a, b - a);
	char *end = nullptr;
	v = strtod(t.c_str(), &end);
	return end && *end == 0;
}

bool InfoTree::from_string(const std::string& s, bool& v)
{
	size_t a, b; trim_bounds(s, a, b);
	const std::string t = s.substr(a, b - a);
	if (t == "1" || keys_equal(t, "true")) { v = true; return true; }
	if (t == "0" || keys_equal(t, "false")) { v = false; return true; }
	return false;
}

/* --------------------------------------------------------------------- files */

static std::string read_whole(FileSpecifier& path)
{
	OpenedFile f;
	if (!path.Open(f))
		throw InfoTree::unexpected_error(std::string("couldn't open '") + path.GetPath() + "' for reading (error " + std::to_string(path.GetError()) + ")");
	int32 len = 0;
	if (!f.GetLength(len) || len < 0) len = 0;
	std::string s((size_t) len, '\0');
	if (len && !f.Read(len, &s[0]))
		throw InfoTree::unexpected_error(std::string("couldn't read '") + path.GetPath() + "'");
	return s;
}

static void write_whole(FileSpecifier& path, const std::string& s)
{
	OpenedFile f;
	if (!path.OpenForWritingText(f))
		throw InfoTree::unexpected_error(std::string("couldn't open '") + path.GetPath() + "' for writing (error " + std::to_string(path.GetError()) + ")");
	if (!s.empty()) f.Write((int32) s.size(), (void *) s.data());
}

/* ----------------------------------------------------------------------- XML */

namespace {
struct XmlReader {
	const char *p, *end;
	const char *name;
	int line = 1;

	[[noreturn]] void fail(const char *what)
	{
		char b[160];
		snprintf(b, sizeof b, "%s(%d): %s", name ? name : "<unspecified file>", line, what);
		throw InfoTree::parse_error(b);
	}
	bool at(const char *s) const { const size_t n = strlen(s); return (size_t) (end - p) >= n && !memcmp(p, s, n); }
	void adv(size_t n) { for (size_t i = 0; i < n && p < end; i++, p++) if (*p == '\n') line++; }
	void skip_ws() { while (p < end && isspace((unsigned char) *p)) adv(1); }
	static bool name_char(char c) { return isalnum((unsigned char) c) || c == '_' || c == '-' || c == '.' || c == ':' || (unsigned char) c >= 0x80; }
	std::string read_name()
	{
		const char *s = p;
		while (p < end && name_char(*p)) p++;
		if (p == s) fail("expected element name");
		return std::string(s, p);
	}
	static void put_utf8(std::string& out, unsigned long c)
	{
		if (c < 0x80) out += (char) c;
		else if (c < 0x800) { out += (char) (0xC0 | (c >> 6)); out += (char) (0x80 | (c & 63)); }
		else if (c < 0x10000) { out += (char) (0xE0 | (c >> 12)); out += (char) (0x80 | ((c >> 6) & 63)); out += (char) (0x80 | (c & 63)); }
		else { out += (char) (0xF0 | (c >> 18)); out += (char) (0x80 | ((c >> 12) & 63)); out += (char) (0x80 | ((c >> 6) & 63)); out += (char) (0x80 | (c & 63)); }
	}
	// text up to (not including) stop, entities decoded
	void decode_until(char stop, std::string& out)
	{
		while (p < end && *p != stop) {
			if (*p == '&') {
				const char *semi = (const char *) memchr(p, ';', end - p);
				if (!semi) fail("unterminated entity");
				const std::string e(p + 1, semi);
				if (e == "lt") out += '<';
				else if (e == "gt") out += '>';
				else if (e == "amp") out += '&';
				else if (e == "quot") out += '"';
				else if (e == "apos") out += '\'';
				else if (!e.empty() && e[0] == '#') {
					const unsigned long c = (e.size() > 1 && (e[1] == 'x' || e[1] == 'X')) ? strtoul(e.c_str() + 2, nullptr, 16) : strtoul(e.c_str() + 1, nullptr, 10);
					put_utf8(out, c);
				} else fail("unknown entity");
				adv(semi + 1 - p);
			} else { out += *p; adv(1); }
		}
	}
	void skip_until(const char *s)
	{
		while (p < end && !at(s)) adv(1);
		if (p >= end) fail("unexpected end of data");
		adv(strlen(s));
	}
	// the content of an element (or of the document, top == true)
	void content(InfoTree& node, bool top)
	{
		for (;;) {
			if (p >= end) { if (top) return; fail("unexpected end of data"); }
			if (*p != '<') {
				std::string text;
				decode_until('<', text);
				if (!top) node.data() += text;
				else for (char c : text) if (!isspace((unsigned char) c)) fail("text outside the root element");
				continue;
			}
			if (at("<!--")) {
				adv(4);
				const char *s = p;
				skip_until("-->");
				node.push_back(InfoTree::value_type("<xmlcomment>", InfoTree(std::string(s, p - 3))));
				continue;
			}
			if (at("<![CDATA[")) {
				adv(9);
				const char *s = p;
				skip_until("]]>");
				node.data() += std::string(s, p - 3);
				continue;
			}
			if (at("<?")) { skip_until("?>"); continue; }
			if (at("<!")) {	// (a doctype, its internal subset included: skipped)
				const char *gt = (const char *) memchr(p, '>', end - p), *br = (const char *) memchr(p, '[', end - p);
				if (br && gt && br < gt) skip_until("]>"); else skip_until(">");
				continue;
			}
			if (at("</")) {
				if (top) fail("unexpected closing tag");
				return;	// (the caller checks the name)
			}
			element(node);
		}
	}
	void element(InfoTree& parent)
	{
		adv(1);	// <
		const std::string tag = read_name();
		InfoTree& el = parent.push_back(InfoTree::value_type(tag, InfoTree()))->second;
		InfoTree *attrs = nullptr;
		for (;;) {
			skip_ws();
			if (p >= end) fail("unexpected end of data");
			if (at("/>")) { adv(2); return; }
			if (*p == '>') { adv(1); break; }
			const std::string an = read_name();
			skip_ws();
			if (p >= end || *p != '=') fail("expected =");
			adv(1);
			skip_ws();
			if (p >= end || (*p != '"' && *p != '\'')) fail("expected attribute value");
			const char q = *p;
			adv(1);
			std::string val;
			decode_until(q, val);
			if (p >= end) fail("unterminated attribute value");
			adv(1);
			if (!attrs) attrs = &el.push_back(InfoTree::value_type("<xmlattr>", InfoTree()))->second;
			attrs->push_back(InfoTree::value_type(an, InfoTree(val)));
		}
		content(el, false);
		adv(2);	// </
		const std::string close = read_name();
		if (close != tag) fail("mismatched closing tag");
		skip_ws();
		if (p >= end || *p != '>') fail("expected >");
		adv(1);
	}
};

void xml_escape(std::string& out, const std::string& s, bool attr)
{
	for (char c : s) {
		switch (c) {
			case '<': out += "&lt;"; break;
			case '>': out += "&gt;"; break;
			case '&': out += "&amp;"; break;
			case '"': if (attr) { out += "&quot;"; break; } out += c; break;
			default: out += c;
		}
	}
}

void xml_write(std::string& out, const std::string& name, const InfoTree& t, int depth)
{
	const std::string indent((size_t) depth * 2, ' ');
	if (name == "<xmlcomment>") { out += indent + "<!--" + t.data() + "-->\n"; return; }
	out += indent + "<" + name;
	bool has_children = false;
	for (const InfoTree::value_type& c : t) {
		if (c.first == "<xmlattr>") {
			for (const InfoTree::value_type& a : c.second) { out += " " + a.first + "=\""; xml_escape(out, a.second.data(), true); out += "\""; }
		} else has_children = true;
	}
	if (!has_children && t.data().empty()) { out += "/>\n"; return; }
	out += ">";
	xml_escape(out, t.data(), false);
	if (has_children) {
		out += "\n";
		for (const InfoTree::value_type& c : t)
			if (c.first != "<xmlattr>") xml_write(out, c.first, c.second, depth + 1);
		out += indent;
	}
	out += "</" + name + ">\n";
}
}	// namespace

InfoTree InfoTree::load_xml_text(const char *text, size_t len, const char *name)
{
	XmlReader r;
	r.p = text; r.end = text + len; r.name = name;
	if (len >= 3 && (unsigned char) text[0] == 0xEF && (unsigned char) text[1] == 0xBB && (unsigned char) text[2] == 0xBF) r.p += 3;	// (UTF-8 mark)
	InfoTree root;
	r.content(root, true);
	return root;
}

InfoTree InfoTree::load_xml(FileSpecifier filename)
{
	const std::string s = read_whole(filename);
	return load_xml_text(s.data(), s.size(), filename.GetPath());
}


std::string InfoTree::xml_text() const
{
	std::string out = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
	for (const value_type& c : m_children) xml_write(out, c.first, c.second, 0);
	return out;
}

void InfoTree::save_xml(FileSpecifier filename) const { write_whole(filename, xml_text()); }

/* ----------------------------------------------------------------------- INI */

static InfoTree ini_parse(const std::string& s)
{
	InfoTree root;
	InfoTree *section = nullptr;
	size_t pos = 0;
	int line = 0;
	while (pos <= s.size()) {
		size_t nl = s.find('\n', pos);
		if (nl == std::string::npos) nl = s.size();
		std::string l = s.substr(pos, nl - pos);
		pos = nl + 1;
		line++;
		size_t a = 0, b = l.size();
		while (a < b && isspace((unsigned char) l[a])) a++;
		while (b > a && isspace((unsigned char) l[b - 1])) b--;
		l = l.substr(a, b - a);
		if (l.empty() || l[0] == ';' || l[0] == '#') continue;
		if (l[0] == '[') {
			const size_t close = l.find(']');
			if (close == std::string::npos) throw InfoTree::ini_error("line " + std::to_string(line) + ": unmatched '['");
			std::string name = l.substr(1, close - 1);
			section = &root.push_back(InfoTree::value_type(name, InfoTree()))->second;
			continue;
		}
		const size_t eq = l.find('=');
		if (eq == std::string::npos) throw InfoTree::ini_error("line " + std::to_string(line) + ": '=' character not found");
		std::string key = l.substr(0, eq), val = l.substr(eq + 1);
		while (!key.empty() && isspace((unsigned char) key.back())) key.pop_back();
		size_t v0 = 0; while (v0 < val.size() && isspace((unsigned char) val[v0])) v0++;
		val = val.substr(v0);
		(section ? section : &root)->push_back(InfoTree::value_type(key, InfoTree(val)));
		if (pos > s.size()) break;
	}
	return root;
}

static std::string ini_render(const InfoTree& t)
{
	std::string out;
	for (const InfoTree::value_type& c : t)
		if (c.second.empty()) out += c.first + "=" + c.second.data() + "\n";
	for (const InfoTree::value_type& c : t)
		if (!c.second.empty()) {
			out += "[" + c.first + "]\n";
			for (const InfoTree::value_type& k : c.second) out += k.first + "=" + k.second.data() + "\n";
		}
	return out;
}

InfoTree InfoTree::load_ini_text(const std::string& text) { return ini_parse(text); }
std::string InfoTree::ini_text() const { return ini_render(*this); }
InfoTree InfoTree::load_ini(FileSpecifier filename) { return ini_parse(read_whole(filename)); }
void InfoTree::save_ini(FileSpecifier filename) const { write_whole(filename, ini_render(*this)); }

#endif	// A1_N64
