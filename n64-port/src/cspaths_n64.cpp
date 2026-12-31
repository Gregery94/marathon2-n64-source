/*
 * cspaths for the N64: replaces CSeries/cspaths_sdl.cpp.
 *
 * Game data is read from the ROM filesystem (rom:/). Preferences, saved
 * games and logs go to the flashcart SD card when the build has N64_SD_SAVES,
 * and are otherwise disabled (empty path), which Aleph One treats as "don't save".
 */
#include "cspaths.h"
#include "alephversion.h"

static std::string writable(const char *sub)
{
#ifdef N64_SD_SAVES
	return std::string("sd:/marathon64") + (sub[0] ? "/" : "") + sub;
#else
	(void)sub;
	return "";
#endif
}

std::string get_data_path(CSPathType type)
{
	switch (type) {
		case kPathDefaultData:      return "rom:";
		case kPathBundleData:       return "";
		case kPathLegacyData:       return "";
		case kPathLocalData:        return writable("");
		case kPathLogs:             return writable("");
		case kPathPreferences:      return writable("");
		case kPathLegacyPreferences:return "";
		case kPathScreenshots:      return "";
		case kPathSavedGames:       return writable("Saved Games");
		case kPathQuickSaves:       return writable("Quick Saves");
		case kPathImageCache:       return "";
		case kPathRecordings:       return "";
	}
	return "";
}

char get_path_list_separator() { return ';'; }
std::string get_application_name() { return std::string(A1_DISPLAY_NAME); }
std::string get_application_identifier() { return std::string("org.bungie.source.AlephOne"); }
