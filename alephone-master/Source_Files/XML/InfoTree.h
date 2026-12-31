#ifndef _INFO_TREE_
#define _INFO_TREE_

/*

	Copyright (C) 2015 and beyond by Jeremiah Morris
	and the "Aleph One" developers.
 
	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	This license is contained in the file "COPYING",
	which is included with this source code; it is available online at
	http://www.gnu.org/licenses/gpl.html

	Boost.PropertyTree-based structured-data reader and writer
*/


#include "cseries.h"
#include "FileHandler.h"
#include "FontHandler.h"
#include "map.h"
#include "world.h"

#include <string>
#include <type_traits>

#ifdef A1_N64
/*
 * The N64's InfoTree: the same interface as Aleph One's Boost.PropertyTree-
 * based one (a case-insensitive tree of named children, XML attributes under
 * "<xmlattr>", text as a node's data), with a small XML and INI reader and
 * writer of its own and plain C conversions instead of Boost's stream-based
 * ones. Boost.PropertyTree's parsers and its per-type stream translators
 * (instantiated in every file that reads MML) were a large part of the
 * program, which on the N64 sits in RAM. (XML/InfoTree_n64.cpp)
 */
#include <list>
#include <stdexcept>
#include <cstdlib>
#include <cstdio>
#include <boost/optional.hpp>
#include <limits>
#include <iterator>

class InfoTree
{
public:
	typedef std::string key_type;
	typedef std::string data_type;
	typedef std::pair<const std::string, InfoTree> value_type;
	typedef std::list<value_type> list_type;
	typedef list_type::iterator iterator;
	typedef list_type::const_iterator const_iterator;
	typedef iterator assoc_iterator;
	typedef const_iterator const_assoc_iterator;

	struct parse_error : std::runtime_error { explicit parse_error(const std::string& m) : std::runtime_error(m) {} };
	struct ini_error : std::runtime_error { explicit ini_error(const std::string& m) : std::runtime_error(m) {} };
	struct path_error : std::runtime_error { explicit path_error(const std::string& m) : std::runtime_error(m) {} };
	struct data_error : std::runtime_error { explicit data_error(const std::string& m) : std::runtime_error(m) {} };
	struct unexpected_error : std::runtime_error { explicit unexpected_error(const std::string& m) : std::runtime_error(m) {} };

	InfoTree() {}
	explicit InfoTree(const data_type &data) : m_data(data) {}
	InfoTree(const InfoTree&) = default;
	InfoTree(InfoTree&&) = default;
	InfoTree& operator=(InfoTree&& o) = default;
	InfoTree& operator=(const InfoTree& o)	// (a list of pairs with const keys can't be assigned element by element)
	{
		if (this != &o) { m_data = o.m_data; list_type copy(o.m_children); m_children.swap(copy); }
		return *this;
	}

	static InfoTree load_xml(FileSpecifier filename);
	static InfoTree load_xml_text(const char *text, size_t len, const char *name);
	void save_xml(FileSpecifier filename) const;
	std::string xml_text() const;
	// (no std::istringstream/ostringstream versions: the N64 has no C++ streams;
	// load_xml_text, xml_text, load_ini_text, ini_text instead)

	static InfoTree load_ini(FileSpecifier filename);
	void save_ini(FileSpecifier filename) const;
	static InfoTree load_ini_text(const std::string& text);
	std::string ini_text() const;

	// --- the tree (the subset of boost::property_tree::basic_ptree used)
	data_type& data() { return m_data; }
	const data_type& data() const { return m_data; }
	size_t size() const { return m_children.size(); }
	bool empty() const { return m_children.empty(); }
	iterator begin() { return m_children.begin(); }
	iterator end() { return m_children.end(); }
	const_iterator begin() const { return m_children.begin(); }
	const_iterator end() const { return m_children.end(); }
	iterator push_back(const value_type& v) { m_children.push_back(v); return std::prev(m_children.end()); }
	size_t count(const std::string& key) const;
	const_assoc_iterator find(const std::string& key) const;
	assoc_iterator find(const std::string& key);
	const_assoc_iterator not_found() const { return m_children.end(); }
	assoc_iterator not_found() { return m_children.end(); }
	size_t erase(const std::string& key);
	void clear() { m_children.clear(); m_data.clear(); }

	InfoTree& get_child(const std::string& path);
	const InfoTree& get_child(const std::string& path) const;
	const InfoTree *find_child(const std::string& path) const;	// (nullptr: not there)
	InfoTree& put_child(const std::string& path, const InfoTree& value);
	InfoTree& add_child(const std::string& path, const InfoTree& value);

	template<typename T> T get_value() const
	{
		T v;
		if (!from_string(m_data, v)) throw data_error("conversion of data to the requested type failed");
		return v;
	}
	template<typename T> T get_value(const T& def) const { T v; return from_string(m_data, v) ? v : def; }
	std::string get_value(const char *def) const { return get_value<std::string>(std::string(def)); }
	template<typename T> boost::optional<T> get_value_optional() const
	{
		T v;
		if (from_string(m_data, v)) return v;
		return boost::none;
	}
	template<typename T> T get(const std::string& path) const { return get_child(path).get_value<T>(); }
	template<typename T> T get(const std::string& path, const T& def) const
	{
		const InfoTree *c = find_child(path);
		return c ? c->get_value<T>(def) : def;
	}
	template<typename T> void put_value(const T& value) { m_data = to_string(value); }
	template<typename T> InfoTree& put(const std::string& path, const T& value)
	{
		InfoTree *c = walk(path, true);
		c->put_value(value);
		return *c;
	}
	template<typename T> InfoTree& add(const std::string& path, const T& value)
	{
		InfoTree t; t.put_value(value);
		return add_child(path, t);
	}

	// --- Aleph One's own helpers (as before)
	template<typename T> bool read(std::string path, T& value) const
	{
		const InfoTree *c = find_child(path);
		if (!c) return false;
		T v;
		if (!from_string(c->m_data, v)) return false;
		value = v;
		return true;
	}
	template<typename T> bool read_attr(std::string path, T& value) const
	{
		const InfoTree *a = find_child_1("<xmlattr>");
		if (!a) return false;
		return a->read(path, value);
	}
	template<typename T, typename std::enable_if_t<!std::is_enum<T>::value, bool>* = nullptr> bool read_attr_bounded(std::string path, T& value, const T min, const T max) const
	{
		T temp;
		if (read_attr(path, temp) && temp >= min && temp <= max)
		{
			value = temp;
			return true;
		}
		return false;
	}
	template<typename T, typename std::enable_if_t<std::is_enum<T>::value, bool>* = nullptr> bool read_attr_bounded(std::string path, T& value, const T min, const T max) const
	{
		std::underlying_type_t<T> temp;
		if (read_attr(path, temp) &&
			temp >= static_cast<std::underlying_type_t<T>>(min) &&
			temp <= static_cast<std::underlying_type_t<T>>(max))
		{
			value = static_cast<T>(temp);
			return true;
		}
		return false;
	}
	bool read_indexed(std::string path, int16& value, int num_slots, bool allow_none = false) const
	{
		return read_attr_bounded<int16>(path, value, (allow_none ? NONE : 0), num_slots - 1);
	}
	template<typename T> void put_attr(std::string path, const T value)
	{
		put(std::string("<xmlattr>.") + path, value);
	}

	bool read_color(RGBColor& color) const;
	bool read_color(rgb_color& color) const;
	bool read_shape(shape_descriptor& descriptor, bool allow_empty = true) const;
	bool read_damage(damage_definition& definition) const;
	bool read_font(FontSpecifier& font) const;

	bool read_path(std::string key, FileSpecifier& file) const;
	bool read_path(std::string key, char *dest) const;
	bool read_cstr(std::string key, char *dest, int maxlen) const;

	bool read_fixed(std::string key, _fixed& value, float min = -SHRT_MAX, float max = SHRT_MAX) const;
	bool read_wu(std::string key, short& value, float min = -64, float max = 64) const;
	bool read_angle(std::string key, angle& value) const;

	void add_color(std::string path, const RGBColor& color);
	void add_color(std::string path, const RGBColor& color, size_t index);
	void add_color(std::string path, const rgb_color& color);
	void add_color(std::string path, const rgb_color& color, size_t index);
	void put_attr_path(std::string path, std::string filepath);
	void put_cstr(std::string path, std::string cstr);
	void put_attr_cstr(std::string path, std::string cstr);

	// children with this name, in order (case-insensitive, as before)
	class const_child_range
	{
	public:
		class iterator
		{
		public:
			iterator(const_iterator it, const_iterator end, const std::string *key) : m_it(it), m_end(end), m_key(key) { skip(); }
			const InfoTree& operator*() const { return m_it->second; }
			const InfoTree *operator->() const { return &m_it->second; }
			iterator& operator++() { ++m_it; skip(); return *this; }
			bool operator!=(const iterator& o) const { return m_it != o.m_it; }
			bool operator==(const iterator& o) const { return m_it == o.m_it; }
		private:
			void skip() { while (m_it != m_end && !keys_equal(m_it->first, *m_key)) ++m_it; }
			const_iterator m_it, m_end;
			const std::string *m_key;
		};
		const_child_range(const InfoTree *t, const std::string& key) : m_tree(t), m_key(key) {}
		iterator begin() const { return iterator(m_tree->m_children.begin(), m_tree->m_children.end(), &m_key); }
		iterator end() const { return iterator(m_tree->m_children.end(), m_tree->m_children.end(), &m_key); }
		bool empty() const { return !(begin() != end()); }
	private:
		const InfoTree *m_tree;
		std::string m_key;
	};
	const_child_range children_named(std::string key) const { return const_child_range(this, key); }

	static bool keys_equal(const std::string& a, const std::string& b);

	// conversions (as Boost's translators: the whole text, surrounding spaces allowed)
	static bool from_string(const std::string& s, std::string& v) { v = s; return true; }
	static bool from_string(const std::string& s, bool& v);
	static bool from_string(const std::string& s, float& v) { double d; if (!parse_double(s, d)) return false; v = (float) d; return true; }
	static bool from_string(const std::string& s, double& v) { return parse_double(s, v); }
	static bool from_string(const std::string& s, char& v) { if (s.size() != 1) return false; v = s[0]; return true; }
	template<typename T, typename std::enable_if_t<std::is_integral<T>::value, bool>* = nullptr>
	static bool from_string(const std::string& s, T& v)
	{
		long long x;
		if (!parse_ll(s, x)) return false;
		if (std::is_unsigned<T>::value ? (x < 0 || (unsigned long long) x > (unsigned long long) std::numeric_limits<T>::max())
			: (x < (long long) std::numeric_limits<T>::min() || x > (long long) std::numeric_limits<T>::max())) return false;
		v = (T) x;
		return true;
	}
	template<typename T, typename std::enable_if_t<std::is_enum<T>::value, bool>* = nullptr>
	static bool from_string(const std::string& s, T& v)
	{
		std::underlying_type_t<T> u;
		if (!from_string(s, u)) return false;
		v = static_cast<T>(u);
		return true;
	}
	static std::string to_string(const std::string& v) { return v; }
	static std::string to_string(const char *v) { return v; }
	static std::string to_string(char *v) { return v; }
	static std::string to_string(bool v) { return v ? "true" : "false"; }
	static std::string to_string(float v) { char b[32]; snprintf(b, sizeof b, "%.9g", (double) v); return b; }
	static std::string to_string(double v) { char b[40]; snprintf(b, sizeof b, "%.17g", v); return b; }
	static std::string to_string(char v) { return std::string(1, v); }
	template<typename T, typename std::enable_if_t<std::is_integral<T>::value, bool>* = nullptr>
	static std::string to_string(T v)
	{
		char b[32];
		if (std::is_unsigned<T>::value) snprintf(b, sizeof b, "%llu", (unsigned long long) v);
		else snprintf(b, sizeof b, "%lld", (long long) v);
		return b;
	}
	template<typename T, typename std::enable_if_t<std::is_enum<T>::value, bool>* = nullptr>
	static std::string to_string(T v) { return to_string(static_cast<std::underlying_type_t<T>>(v)); }

private:
	static bool parse_ll(const std::string& s, long long& v);
	static bool parse_double(const std::string& s, double& v);
	InfoTree *walk(const std::string& path, bool create);
	const InfoTree *find_child_1(const std::string& key) const;

	data_type m_data;
	list_type m_children;
};

#else
#include <sstream>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/ini_parser.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <boost/range/any_range.hpp>

class InfoTree : public boost::property_tree::iptree
{
public:
	typedef boost::property_tree::xml_parser_error parse_error;
	typedef boost::property_tree::ini_parser_error ini_error;
	typedef boost::property_tree::ptree_bad_path path_error;
	typedef boost::property_tree::ptree_bad_data data_error;
	typedef boost::property_tree::ptree_error unexpected_error;
	
	InfoTree() {}
	explicit InfoTree(const data_type &data) : boost::property_tree::iptree(data) {}
	InfoTree(const boost::property_tree::iptree &rhs) : boost::property_tree::iptree(rhs) {}
	
	static InfoTree load_xml(FileSpecifier filename);
	static InfoTree load_xml(std::istringstream& stream);
	void save_xml(FileSpecifier filename) const;
	void save_xml(std::ostringstream& stream) const;
	
	static InfoTree load_ini(FileSpecifier filename);
	static InfoTree load_ini(std::istringstream& stream);
	void save_ini(FileSpecifier filename) const;
	void save_ini(std::ostringstream& stream) const;

	template<typename T> bool read(std::string path, T& value) const
	{
		try {
			value = get_child(path).get_value<T>();
			return true;
		} catch (const path_error& ep) {} catch (const data_error& ed) {}
		return false;
	}

	template<typename T> bool read_attr(std::string path, T& value) const
	{
		return read(std::string("<xmlattr>.") + path, value);
	}

	template<typename T, typename std::enable_if_t<!std::is_enum<T>::value, bool>* = nullptr> bool read_attr_bounded(std::string path, T& value, const T min, const T max) const
	{
		T temp;
		if (read_attr(path, temp) && temp >= min && temp <= max)
		{
			value = temp;
			return true;
		}
		return false;
	}

	template<typename T, typename std::enable_if_t<std::is_enum<T>::value, bool>* = nullptr> bool read_attr_bounded(std::string path, T& value, const T min, const T max) const
	{
		std::underlying_type_t<T> temp;
		if (read_attr(path, temp) &&
			temp >= static_cast<std::underlying_type_t<T>>(min) &&
			temp <= static_cast<std::underlying_type_t<T>>(max))
		{
			value = static_cast<T>(temp);
			return true;
		}
		return false;
	}
	
	bool read_indexed(std::string path, int16& value, int num_slots, bool allow_none = false) const
	{
		return read_attr_bounded<int16>(path, value, (allow_none ? NONE : 0), num_slots - 1);
	}

	template<typename T> void put_attr(std::string path, const T value)
	{
		put(std::string("<xmlattr>.") + path, value);
	}
	
	bool read_color(RGBColor& color) const;
	bool read_color(rgb_color& color) const;
	bool read_shape(shape_descriptor& descriptor, bool allow_empty = true) const;
	bool read_damage(damage_definition& definition) const;
	bool read_font(FontSpecifier& font) const;
	
	bool read_path(std::string key, FileSpecifier& file) const;
	bool read_path(std::string key, char *dest) const;
	bool read_cstr(std::string key, char *dest, int maxlen) const;
	bool read_fixed(std::string key, _fixed& value, float min = -SHRT_MAX, float max = SHRT_MAX) const;
	bool read_wu(std::string key, short& value, float min = -64, float max = 64) const;
	bool read_angle(std::string key, angle& value) const;
	
	void add_color(std::string path, const RGBColor& color);
	void add_color(std::string path, const RGBColor& color, size_t index);
	void add_color(std::string path, const rgb_color& color);
	void add_color(std::string path, const rgb_color& color, size_t index);
	
	void put_attr_path(std::string path, std::string filepath);
	void put_cstr(std::string path, std::string cstr);
	void put_attr_cstr(std::string path, std::string cstr);
	
	typedef boost::any_range<const InfoTree, boost::forward_traversal_tag, const InfoTree, std::ptrdiff_t> const_child_range;
	const_child_range children_named(std::string key) const;
};

#endif // A1_N64

#endif
