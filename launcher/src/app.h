// The launcher: one SDL window, RmlUi screens on SDL's GPU API (ui/launcher.rml), the build (BuildRunner) and the start
// of the game (game_host). Screens: title menu, first run (the dump), building, mods, settings.
#pragma once
#include "build_runner.h"
#include "config.h"
#include "RmlUi_Platform_SDL.h"
#include "ui_render.h"
#include <RmlUi/Core.h>
#include <SDL3/SDL.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

/* test aid: WITCHTIME_SLOWMO=<n> slows every animation n times (RmlUi's clock), so frames of a 0.3 s motion can be grabbed */
struct SlowSystem : SystemInterface_SDL
{
	double slow = 1;
	std::FILE* log_file = nullptr;     // launcher.log: RmlUi's warnings and errors go there too
	std::string last_error;
	explicit SlowSystem(SDL_Window* w, std::FILE* log = nullptr) : SystemInterface_SDL(w), log_file(log)
	{
		if (const char* e = std::getenv("WITCHTIME_SLOWMO"))
			slow = std::max(1.0, std::atof(e));
	}
	double GetElapsedTime() override { return SystemInterface_SDL::GetElapsedTime() / slow; }
	bool LogMessage(Rml::Log::Type type, const Rml::String& message) override
	{
		if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT || type == Rml::Log::LT_WARNING)
		{
			if (log_file)
			{
				std::fprintf(log_file, "rmlui [%s]: %s\n", type == Rml::Log::LT_WARNING ? "warn" : "error", message.c_str());
				std::fflush(log_file);
			}
			if (type != Rml::Log::LT_WARNING)
				last_error = message;
		}
		return SystemInterface_SDL::LogMessage(type, message);
	}
	// RmlUi's own drops a query (it rebuilds the path from the URL's parts); ui_render.cpp reads a picture's "?a=" alpha
	void JoinPath(Rml::String& out, const Rml::String& document, const Rml::String& path) override
	{
		const size_t q = path.find('?');
		SystemInterface_SDL::JoinPath(out, document, path.substr(0, q));
		if (q != Rml::String::npos)
			out += path.substr(q);
	}
};

struct CheckRow { Rml::String text, right, state; };
struct StepRow { Rml::String num, name, note, right, state; };
struct ModRow { Rml::String name, note, kind; bool on = true; };
struct SettingRow { Rml::String name, note, value; int index = 0; Rml::String bump = "none"; bool off = false; };   // index: the row in setting_defs(); bump: the value's nudge animation after a change
struct MenuRow { Rml::String label, tag; std::string action; bool dim = false; };   // a bar of the title's staircase

class App {
public:
	~App();
	bool init(int argc, char** argv);
	int run();

private:
	Paths paths;
	std::FILE* log_file = nullptr;     // <logs>/launcher.log: this start's versions, drivers and why it stopped
	std::string log_path;
	bool gpu_claimed = false, rml_inited = false;   // how far init got: release_window undoes only that much
	bool draw_err_logged = false;      // a failing frame is logged once, not every refresh
	SDL_Window* window = nullptr;
	SDL_GPUDevice* gpu = nullptr;
	std::unique_ptr<UiRender> render;
	std::unique_ptr<SlowSystem> system;
	TextInputMethodEditor_SDL ime;
	Rml::Context* ctx = nullptr;
	Rml::DataModelHandle model;
	std::vector<SDL_Gamepad*> pads;
	Rml::Input::KeyIdentifier last_nav_key = Rml::Input::KI_UNKNOWN;
	Uint64 last_nav_ms = 0;
	SDL_JoystickID last_nav_pad = 0;
	bool last_nav_from_pad = false;
	int prompts = 4;                // footer hints: 1 Switch, 2 PlayStation, 3 Xbox, 4 keyboard
	bool prompts_fixed = false;     // [general] button_prompts names one; else they follow what was used last
	void prompts_read();
	void prompts_use(int family);
	void prompts_use(SDL_Gamepad* pad);
	std::vector<std::vector<Rml::byte>> font_data;

	// what the screens show (the data model "wt")
	Rml::String screen = "title";
	bool built = false, status_bad = false;
	float hour_deg = 0, minute_deg = 0;   // the title dial's hands, at this machine's local time
	Rml::String status_line, footer_info, version;
	std::vector<MenuRow> menu;
	Rml::String update_tag;            // a newer release to install, or empty
	bool stale = false;                // built by another release than this launcher
	int dump_mode = 1;                 // setup: 0 extracted folder, 1 NSP / XCI packages
	Rml::String dump, update_pkg, prod_keys;
	bool checking = false, verified = false;
	bool move_dump = false;   // setup moves the dump's game data into the build folder instead of copying it
	bool dump_modified = false;    // the last check found files that differ from the supported version
	bool accept_modified = false;  // setup runs with --accept-modified: such a dump is used anyway
	std::vector<CheckRow> checks;
	bool building = false, converting = false;   // converting: the textures (building is true then too)
	float progress = 0;
	int percent = 0;
	Rml::String phase, build_aside, build_line, build_error;
	bool show_log = false;             // the build screen's log box
	std::vector<StepRow> steps;
	std::vector<Rml::String> log;
	std::vector<ModRow> mods;
	std::vector<ModEntry> mod_entries;
	Rml::String mods_summary, mods_error;
	bool mods_rebuild = false;
	std::vector<SettingRow> settings;  // the rows of the tab shown
	int tab = 0;
	float row_step = 26;              // dp each settings row steps right of the one above (refresh_settings)
	int row_count = 0;                // rows of the tab shown (the rows under them come in after these)
	float row_pitch = 56;             // dp from one settings row's top to the next one's
	bool leaving = false;                  // a screen is on its way out (its leaving animations play); next_screen then opens
	Rml::String next_screen; double leave_at = 0;
	int bump_count[64] = {};               // per setting row: how many changes, signed by the last one                       
	Rml::String tex_note, tex_action, tex_switch;  // settings: the converted textures (#54); tex_switch: "Turn off"/"Turn on" (#136)
	bool tex_remove = false;
	Rml::String shortcut_note = "Starts the game without the launcher";   // settings: the desktop shortcut (#143), then where it is
	Rml::String vendor_note;               // settings, Upscaling: the vendors' upscaler files (wtbuild runtimes), or the download's state
	Rml::String vendor_why;                // why the last download failed, whole
	bool get_dlss = false, get_fsr4 = false, get_xess = false, vendor_row = false;   // their Get buttons; vendor_row: this system uses one of them
	int vendor_seen = 0;                   // the download's state as the row last showed it

	// work for the main loop
	BuildRunner runner;
	enum class Job { none, verify, build, textures } job = Job::none;
	bool running = true, want_play = false, want_focus = true;
	int program = 0;                   // the program the next Play starts (game_host.h; a program switch sets it)
	bool after_switch = false;
	bool play_only = false;            // --play: the game starts at once, and the launcher ends with it
	bool update_offered = false;       // --play held for a newer release once; Play then starts the game and still ends with it
	bool play_after_stop = false;      // Play during the texture conversion: it is stopped, and the game starts when it has
	bool typed = false;                // the dump folder's box was typed or clicked in since the screen opened
	int returned_code = -1;            // --returned <code>: the game just ended
	bool intro = false;                // the title's logo breaks (witch.rcss): once a start, not after a game or with --play
	std::mutex picked_mutex;
	std::string picked_folder;         // from the file/folder dialog (another thread)
	int picked_target = 0;             // 0 = dump, 1 = update_pkg, 2 = prod_keys
	bool picked = false;
	SDL_AudioStream* sound_stream = nullptr;   // navigation sounds (issue 141): open from the first one until Play
	bool sound_failed = false;
	Rml::Element* last_focus = nullptr;        // the control the focus was in at the last frame
	int update_seen = 0;               // the update's state and line as the title last showed them
	Rml::String update_message;

	void open_log();
	void close_log();
	void log_line(const char* fmt, ...);
	void fail(const std::string& message);
	bool create_window();
	std::string icon_file() const;
	void use_icon();
	bool create_ui();
	void bind_model();
	void handle(SDL_Event& ev);
	bool key(Rml::Input::KeyIdentifier k);
	void hover_focus();
	bool hint_click(float x);
	void back();
	void tick();
	void tick_clock();
	void draw();
	void rescale();
	void focus_first();

	void go(const Rml::String& to);
	void go_now(const Rml::String& to);
	void refresh_title();
	void refresh_build();
	void refresh_mods();
	void refresh_settings(int bumped = -1);
	void set_tab(int t);
	void set_dump_mode(int mode);
	void step_setting(int index, int dir);
	void convert_textures();
	void remove_textures();
	void switch_textures();
	void get_runtimes(const char* vendor);
	void toggle_mod(int index);
	void check_dump();
	void start_build();
	void browse(int target = 0);
	void play();
	void release_window();
	void sound(int which);
	void close_sound();
};

// witch-time --prepare <wtbuild setup's arguments>: the build without a window, for RecompLauncher's setup step (app.cpp)
int prepare_main(int argc, char** argv);
