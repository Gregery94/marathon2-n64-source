/*
 * The N64 build has no console (Aleph One's Misc/Console.cpp isn't built:
 * Makefile.n64). There's no keyboard for chat or for typing Lua and
 * commands, the scenario defines no kill messages (MML "carnage"
 * messages), and there's no "save level" command. The class stays, so
 * the game's calls to it still work; its input is never active and the
 * rest does nothing.
 */
#include "cseries.h"
#include "Console.h"

void CommandParser::register_command(std::string, std::function<void(const std::string&)>) {}
void CommandParser::register_command(std::string, const CommandParser&) {}
void CommandParser::unregister_command(std::string) {}
void CommandParser::parse_and_execute(const std::string&) {}

Console::Console() : m_active(false), m_carnage_messages_exist(false), m_use_lua_console(true) {}
Console *Console::instance()
{
	static Console *m_instance = new Console;
	return m_instance;
}

void Console::enter() {}
void Console::abort() {}
void Console::del() {}
void Console::backspace() {}
void Console::clear() {}
void Console::forward_clear() {}
void Console::transpose() {}
void Console::delete_word() {}
void Console::textEvent(const SDL_Event &) {}
void Console::up_arrow() {}
void Console::down_arrow() {}
void Console::left_arrow() {}
void Console::right_arrow() {}
void Console::line_home() {}
void Console::line_end() {}
void Console::activate_input(std::function<void (const std::string&)>, const std::string&) {}
void Console::deactivate_input() {}
int Console::cursor_position() { return 0; }
void Console::register_macro(std::string, std::string) {}
void Console::unregister_macro(std::string) {}
void Console::clear_macros() {}
void Console::set_carnage_message(int16, const std::string&, const std::string&) {}
void Console::report_kill(int16, int16, int16) {}
void Console::clear_carnage_messages() {}
void Console::register_save_commands() {}
void Console::clear_saves() {}

void reset_mml_console() {}
void parse_mml_console(const InfoTree&) {}
