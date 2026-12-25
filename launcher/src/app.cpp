#include "app.h"
#include "game_host.h"
#include "platform.h"
#include "ui_render.h"
#include "update.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <thread>
#include <sys/stat.h>

namespace {

// the layout size of every screen, in dp; the window scales it (rescale)
constexpr float LAYOUT_W = 1280, LAYOUT_H = 800;

// the build's steps as five rows a player follows, and how much of the whole build each step is (about)
struct Group { const char *num, *name, *note; std::vector<std::string> steps; };
const std::vector<Group>& groups()
{
	static const std::vector<Group> g = {
		{"I", "Check your dump", "Tools, version and every data file", {"deps", "verify"}},
		{"II", "Unpack and apply mods", "Code files and your code mods", {"convert", "mods"}},
		{"III", "Translate the code", "Switch code to portable C", {"tables", "lift"}},
		{"IV", "Compile", "The longest step", {"compile"}},
		{"V", "Link and finish", "The picture book, menu text, self-test", {"link", "book", "text", "check"}},
	};
	return g;
}
float weight(const std::string& step)
{
	static const std::vector<std::pair<std::string, float>> w = {{"deps", 1}, {"verify", 6}, {"convert", 1}, {"mods", 1}, {"tables", 4},
		{"lift", 20}, {"compile", 47}, {"link", 6}, {"book", 10}, {"text", 2}, {"check", 2}};
	for (auto& [s, v] : w)
		if (s == step)
			return v / 100.f;
	return 0;
}
int step_index(const std::string& step)
{
	const auto& s = BuildRunner::steps();
	auto it = std::find(s.begin(), s.end(), step);
	return it == s.end() ? -1 : int(it - s.begin());
}
const char* phase_of(const std::string& step)
{
	static const std::vector<std::pair<std::string, const char*>> p = {{"deps", "checking tools"}, {"verify", "checking your dump"},
		{"convert", "unpacking"}, {"mods", "applying mods"}, {"tables", "reading the SDK"}, {"lift", "translating"},
		{"compile", "compiling"}, {"link", "linking"}, {"book", "building the picture book"}, {"text", "making menu text"}, {"check", "self-testing"}};
	for (auto& [s, v] : p)
		if (s == step)
			return v;
	return "working";
}

struct SettingDef {
	const char *key, *name, *note;
	std::vector<std::pair<const char*, const char*>> options;   // value in the file, what the screen shows
	int tab = 0;                                                // the section of the settings screen: 0 Display, 1 Graphics, 2 Upscaling, 3 Controls, 4 General
	const char *dflt = nullptr;                                 // the reader's value when the key is not in the file; else the first option
	const char *file = "/graphics.ini", *section = "";
};
#if defined(_WIN32)
#define UPSCALER_NOTE "DLSS, FSR 4 and XeSS need their files (below)"
#elif defined(__linux__) && defined(__x86_64__)
#define UPSCALER_NOTE "DLSS: file below; FSR 4 and XeSS: Windows"
#else
#define UPSCALER_NOTE "DLSS: Windows/Linux PCs; FSR 4, XeSS: Windows"
#endif
// The names and values of the game's own PC settings panel (runtime/pcmenu.c), so the two read alike. A note has to fit
// its row beside the value: about 45 letters.
const std::vector<SettingDef>& setting_defs()
{
	static const std::vector<SettingDef> d = {
		{"window", "Display mode", "Windowed, or the monitor the window is on", {{"windowed", "Windowed"}, {"borderless", "Borderless"}, {"fullscreen", "Fullscreen"}}, 0},
		{"size", "Window size", "The window in windowed mode",     // the file's width and height (read_setting)
			{{"1280x720", "1280 × 720"}, {"1600x900", "1600 × 900"}, {"1920x1080", "1920 × 1080"}, {"2560x1440", "2560 × 1440"}, {"3840x2160", "3840 × 2160"}}, 0},
		{"vsync", "Vertical sync", "Auto locks to a 60 / 120 / 240 Hz display",
			{{"auto", "Auto"}, {"display", "Display"}, {"clock", "Clock"}, {"off", "Off"}, {"on", "On"}, {"mailbox", "Mailbox"}}, 0},
		{"frame_rate", "Frame rate", "Above 60 is experimental; next start",
			{{"30", "30 fps"}, {"40", "40 fps"}, {"60", "60 fps"}, {"90", "90 fps"}, {"120", "120 fps"}, {"144", "144 fps"}, {"165", "165 fps"}, {"240", "240 fps"}}, 0, "60"},
		{"frame_time_overlay", "Performance overlay", "Frame rate and frame time, top right", {{"off", "Off"}, {"on", "On"}}, 0},
		{"graphics_preset", "Graphics preset", "Sets resolution, HUD, AO, debanding, detail", {{"low", "Low"}, {"medium", "Medium"}, {"high", "High"}, {"ultra", "Ultra"}}, 0},   // read_setting; on Display: Graphics has no room left above the band
		{"resolution_scale", "Internal resolution", "What the game renders at; 900p is its own",
			{{"0.4", "360p"}, {"0.5", "450p"}, {"0.6", "540p"}, {"0.75", "675p"}, {"0.8", "720p"}, {"1.0", "900p"}, {"1.2", "1080p"}, {"1.6", "1440p"}, {"2.0", "1800p"}, {"2.4", "2160p"}, {"3.0", "2700p"}},
			1, "1.0"},
		{"model_lod", "Model detail", "Highest keeps the finest detail at any distance", {{"game", "Game"}, {"highest", "Highest"}}, 1},
		{"film_grain", "Film grain", "The game's moving noise; the vignette stays", {{"on", "On"}, {"off", "Off"}}, 1},
		{"deband", "Debanding", "Smooths the color bands of dark skies and fog", {{"on", "On"}, {"off", "Off"}}, 1},
		{"ambient_occlusion", "Ambient occlusion", "Soft shadows in corners; costs some GPU time", {{"off", "Off"}, {"on", "On"}}, 1},
		{"ambient_occlusion_strength", "AO strength", "How dark it gets; lower is subtler", {{"25", "25 %"}, {"50", "50 %"}, {"75", "75 %"}, {"100", "100 %"}}, 1, "75"},
		{"ambient_occlusion_radius", "AO radius", "How far ambient occlusion reaches", {{"0.25", "0.25 m"}, {"0.5", "0.5 m"}, {"1", "1 m"}, {"2", "2 m"}}, 1, "1"},
		{"color_depth", "Color depth", "Finer color steps in fog, glows and dark skies", {{"8", "8-bit (Game)"}, {"16", "16-bit"}}, 1},
		{"effects", "Effects", "Reduced hides player and weapon trails", {{"game", "Game"}, {"reduced", "Reduced"}}, 1},
		{"hdr", "HDR", "Auto follows the desktop's HDR", {{"auto", "Auto"}, {"off", "Off"}, {"on", "On"}}, 1},
		{"hdr_paper_white", "HDR white", "White with HDR on; Auto is the desktop's",
			{{"auto", "Auto"}, {"100", "100 nits"}, {"150", "150 nits"}, {"200", "200 nits"}, {"250", "250 nits"}, {"300", "300 nits"}, {"400", "400 nits"}}, 1},
		{"hdr_peak", "HDR peak", "Your monitor's peak brightness",
			{{"auto", "Auto"}, {"400", "400 nits"}, {"600", "600 nits"}, {"800", "800 nits"}, {"1000", "1000 nits"}, {"1500", "1500 nits"}, {"2000", "2000 nits"}, {"4000", "4000 nits"}}, 1},
		{"aspect", "Picture fit", "Keep the picture's shape, or fill the window", {{"keep", "Keep shape"}, {"stretch", "Stretch"}}, 1},
		{"aspect_ratio", "Aspect ratio", "Unlocked takes the window's shape; next start", {{"16:9", "Fixed"}, {"auto", "Unlocked"}}, 1},
		{"hud_area", "HUD layout", "Wider than 16:9: at the edges, or centred", {{"screen", "Full Screen"}, {"16:9", "Centered"}}, 1},
		{"hud_upscale", "HUD upscaling", "Sharpens HUD textures on GPU; 4x for 4K", {{"off", "Off"}, {"2x", "2x"}, {"4x", "4x"}}, 1, "off"},
		{"upscaler", "Upscaling", UPSCALER_NOTE,
			{{"off", "Off"}, {"fsr3", "FSR 3 Native AA"}, {"fsr3_quality", "FSR 3 Quality"}, {"fsr3_balanced", "FSR 3 Balanced"}, {"fsr3_performance", "FSR 3 Performance"}, {"fsr3_ultra_performance", "FSR 3 Ultra Performance"},
			 {"dlaa", "DLAA"}, {"dlss_quality", "DLSS Quality"}, {"dlss_balanced", "DLSS Balanced"}, {"dlss_performance", "DLSS Performance"}, {"dlss_ultra_performance", "DLSS Ultra Performance"},
			 {"fsr4", "FSR 4 Native AA"}, {"fsr4_quality", "FSR 4 Quality"}, {"fsr4_balanced", "FSR 4 Balanced"}, {"fsr4_performance", "FSR 4 Performance"}, {"fsr4_ultra_performance", "FSR 4 Ultra Performance"},
			 {"xess", "XeSS Native AA"}, {"xess_quality", "XeSS Quality"}, {"xess_balanced", "XeSS Balanced"}, {"xess_performance", "XeSS Performance"}, {"xess_ultra_performance", "XeSS Ultra Performance"},
			 {"fsr1", "FSR 1"}, {"fsr1_quality", "FSR 1 Quality"}, {"fsr1_balanced", "FSR 1 Balanced"}, {"fsr1_performance", "FSR 1 Performance"}, {"fsr1_ultra_performance", "FSR 1 Ultra Performance"},
			 {"taa", "TAA"}, {"taa_quality", "TAA Quality"}, {"taa_balanced", "TAA Balanced"}, {"taa_performance", "TAA Performance"}, {"taa_ultra_performance", "TAA Ultra Performance"}}, 2},
		{"sharpness", "Sharpness", "After the upscaler; needs Upscaling on",
			{{"0", "Off"}, {"20", "20 %"}, {"40", "40 %"}, {"60", "60 %"}, {"80", "80 %"}, {"100", "100 %"}}, 2},
		{"frame_generation", "Frame generation", "Motion Warp: built in; FSR/DLSS: DLLs + upscaler", {{"off", "Off"}, {"on", "On"}}, 2},
		{"frame_generator", "Frame generation: type", "Motion Warp (built in), FSR, or DLSS (RTX 40+)", {{"fsr", "FSR"}, {"dlss", "DLSS"}, {"warp", "Motion Warp"}}, 2},
		{"frame_generation_hud", "Frame generation: HUD", "On keeps the HUD sharp on generated pictures", {{"on", "On"}, {"off", "Off"}}, 2},
		{"button_prompts", "Button prompts", "Auto follows what you use",
			{{"auto", "Auto"}, {"playstation", "PlayStation"}, {"xbox", "Xbox"}, {"switch", "Switch"}, {"keyboard", "Keyboard"}}, 3, nullptr, "/controllers.ini", "general"},
		{"swap_confirm", "Swap Confirm", "Menus only: B confirms, A goes back", {{"off", "Off"}, {"on", "On"}}, 3, nullptr, "/controllers.ini", "general"},
		{"layout", "Face buttons", "By position (Switch) or by printed letter",
			{{"auto", "Auto"}, {"positional", "Position"}, {"labels", "Printed letter"}}, 3, nullptr, "/controllers.ini", "general"},
		{"deadzone", "Stick dead zone", "Raise it if a stick drifts on its own",
			{{"0.00", "0 %"}, {"0.05", "5 %"}, {"0.10", "10 %"}, {"0.15", "15 %"}, {"0.20", "20 %"},
			 {"0.25", "25 %"}, {"0.30", "30 %"}, {"0.35", "35 %"}, {"0.40", "40 %"}, {"0.45", "45 %"}, {"0.50", "50 %"}},
			3, "0.10", "/controllers.ini", "general"},
		{"mouse_spin", "Mouse spin", "Circle the mouse for spins and Bullet Climax",
			{{"on", "On"}, {"off", "Off"}}, 3, nullptr, "/controllers.ini", "keyboard"},
		{"language", "Language", "Auto follows your system language; next start",
			{{"auto", "Auto"}, {"en-US", "English"}, {"fr", "French"}, {"de", "German"}, {"it", "Italian"},
			 {"es", "Spanish"}, {"ja", "Japanese"}, {"ko", "Korean"}, {"zh-Hans", "Chinese (Simp.)"},
			 {"zh-Hant", "Chinese (Trad.)"}, {"ru", "Russian"}}, 4},
		{"audio_output", "Audio output", "Surround is the game's 5.1 mix; next start", {{"stereo", "Stereo"}, {"surround", "Surround (5.1)"}}, 4, "stereo"},
		{"volume", "Volume", "Above 100 % loud passages can distort",
			{{"0", "Muted"}, {"25", "25 %"}, {"50", "50 %"}, {"75", "75 %"}, {"100", "100 %"}, {"125", "125 %"}, {"150", "150 %"}, {"175", "175 %"}, {"200", "200 %"}}, 4, "100"},
		// the launcher's own (config/launcher.ini; the game never reads it): App::sound
		{"sounds", "Launcher sounds", "Soft ticks as you move through these screens", {{"on", "On"}, {"off", "Off"}}, 4, nullptr, "/launcher.ini"},
		{"icon", "Launcher icon", "The window's, and a new desktop shortcut's", {{"standard", "Standard"}, {"ornate", "Ornate dial"}}, 4, nullptr, "/launcher.ini"},   // App::use_icon
	};
	return d;
}
const char* default_value(const SettingDef& d) { return d.dflt ? d.dflt : d.options.front().first; }
bool same_value(const std::string& a, const std::string& b)
{
	char *ea = nullptr, *eb = nullptr;
	double x = std::strtod(a.c_str(), &ea), y = std::strtod(b.c_str(), &eb);
	if (ea != a.c_str() && !*ea && eb != b.c_str() && !*eb)
		return std::fabs(x - y) < 1e-6;
	return SDL_strcasecmp(a.c_str(), b.c_str()) == 0;
}
int option_index(const SettingDef& d, const std::string& value)
{
	for (size_t i = 0; i < d.options.size(); i++)
		if (same_value(d.options[i].first, value))
			return int(i);
	return -1;
}
// a value's first two numbers (1.4; 1366x768; 16:10), false when it starts with none (auto, game)
bool numbers(const char* s, double& a, double& b)
{
	char* e = nullptr;
	a = std::strtod(s, &e);
	b = e != s && *e ? std::strtod(e + 1, nullptr) : 0;
	return e != s;
}
bool before(double a0, double a1, double b0, double b1) { return a0 < b0 || (a0 == b0 && a1 < b1); }
// the option a press goes to. From a value not in the list (another version's, or the file edited by hand) the nearest
// one that way by its numbers (1.4 -> 1.2 or 1.6, 1280x800 -> 1280x720 or 1600x900); past the ends it wraps, as the list does
int next_option(const SettingDef& d, const std::string& value, int dir)
{
	const int n = int(d.options.size());
	if (const int i = option_index(d, value); i >= 0)
		return (i + dir + n) % n;
	double v0, v1, o0, o1, b0 = 0, b1 = 0;
	int best = -1;
	for (int k = 0, num = numbers(value.c_str(), v0, v1); k < n && num; k++)
		if (numbers(d.options[size_t(k)].first, o0, o1) && (dir > 0 ? before(v0, v1, o0, o1) : before(o0, o1, v0, v1)) &&
			(best < 0 || (dir > 0 ? before(o0, o1, b0, b1) : before(b0, b1, o0, o1))))
			best = k, b0 = o0, b1 = o1;
	return best >= 0 ? best : dir > 0 ? 0 : n - 1;
}
// from Moon River #133: no key of its own, it sets these (runtime/gfx_options.c gfx_presets, the same values)
static const char* const k_preset_keys[5] = {"resolution_scale", "hud_upscale", "deband", "model_lod", "ambient_occlusion"};
static const char* const k_presets[4][6] = {
	{"low", "0.5", "off", "off", "game", "off"},
	{"medium", "1.0", "off", "on", "game", "off"},
	{"high", "1.2", "2x", "on", "highest", "on"},
	{"ultra", "1.6", "4x", "on", "highest", "on"},
};
// a row's value in its file. Window size is two keys there, width and height (runtime/pcmenu.c's A_SIZE does the same);
// the graphics preset is the one its five keys match, else Custom
std::string read_setting(const std::string& config, const SettingDef& d)
{
	const std::string ini = config + d.file;
	if (!std::strcmp(d.key, "size"))
		return ini_get(ini, "", "width", "1280") + "x" + ini_get(ini, "", "height", "720");   // gfx_options.c's defaults
	if (!std::strcmp(d.key, "graphics_preset"))
	{
		static const char* const dflt[5] = {"1.0", "off", "on", "game", "off"};   // the rows' defaults
		for (const auto& p : k_presets)
		{
			int m = 0;
			while (m < 5 && same_value(ini_get(ini, "", k_preset_keys[m], dflt[m]), p[m + 1]))
				m++;
			if (m == 5)
				return p[0];
		}
		return "Custom";
	}
	return ini_get(ini, d.section, d.key, default_value(d));
}
// borderless and fullscreen take the monitor's size, so the window size row is greyed out (pcmenu.c's lock 3)
bool setting_off(const std::string& config, const SettingDef& d)
{
	return !std::strcmp(d.key, "size") && ini_get(config + d.file, "", "window", "windowed") != "windowed";
}
void write_setting(const std::string& config, const SettingDef& d, const std::string& value)
{
	const std::string ini = config + d.file;
	if (!std::strcmp(d.key, "graphics_preset"))
	{
		for (const auto& p : k_presets)
			if (value == p[0])
				for (int m = 0; m < 5; m++)
					ini_set(ini, "", k_preset_keys[m], p[m + 1]);
		return;
	}
	if (const size_t x = value.find('x'); !std::strcmp(d.key, "size") && x != std::string::npos)
	{
		ini_set(ini, "", "width", value.substr(0, x));
		ini_set(ini, "", "height", value.substr(x + 1));
	}
	else
		ini_set(ini, d.section, d.key, value);
}

std::string minutes(double s)
{
	char b[32];
	std::snprintf(b, sizeof b, s < 60 ? "%.0f s" : "%.0f min", s < 60 ? s : s / 60);
	return b;
}

// #54: 15.7 GB stay; up to 3.2 GB more while the largest archive family is unpacked
const double TEX_NEED = 19.5e9;
double folder_bytes(const std::string& dir)
{
	std::error_code ec;
	double used = 0;
	for (const auto& e : std::filesystem::directory_iterator(dir, ec))
		if (e.is_regular_file(ec))
			used += double(e.file_size(ec));
	return used;
}

// why BuildRunner::start failed: a checkout where wtbuild was never built is told how to build it
const char* start_error(const std::string& repo)
{
	return build_command(repo, "setup").empty() ? NO_BUILD_TOOL : "The build tool cannot be started.";
}

// The vendors' upscaler files: wtbuild runtimes downloads them, once the player pressed Get DLSS / Get FSR 4 / Get XeSS under
// the licence the Upscaling tab names, in the background; one download at a time. gen counts its changes for tick().
struct VendorFetch {
	std::mutex m;
	bool busy = false;
	int gen = 0;
	std::string said;      // the last download's last line: what it did, or why not
};
VendorFetch& vendor_fetch()
{
	static VendorFetch* v = new VendorFetch;   // never freed: a download still running at exit finds it
	return *v;
}
#if defined(_WIN32) || (defined(__linux__) && defined(__x86_64__))
// the file the game looks for beside witch-time(.exe), in its pinned version or the player's own (runtime/nvn_vk_dlss.c)
bool has_dlss(const std::string& root)
{
#ifdef _WIN32
	return file_exists(root + "/nvngx_dlss.dll");    // (frame generation's nvngx_dlssg.dll is optional: the game's log says when it is missing)
#else
	std::error_code ec;
	for (const auto& e : std::filesystem::directory_iterator(root, ec))
		if (e.path().filename().string().rfind("libnvidia-ngx-dlss.so", 0) == 0)
			return true;
	return false;
#endif
}
#endif

bool is_pkg_path(const std::string& p)
{
	if (p.size() < 4)
		return false;
	std::string ext = p.substr(p.size() - 4);
	for (char& c : ext)
		c = char(std::tolower(static_cast<unsigned char>(c)));
	return ext == ".nup" || ext == ".nsp" || ext == ".xci";
}

} // namespace

// ---------------------------------------------------------------------------------------------------- start and loop
App::~App()
{
	release_window();
	if (window)
	{
		SDL_DestroyWindow(window);
		window = nullptr;
	}
	close_log();
}

// written fresh at every start: the Windows launcher has no console, so a start that stops leaves its reason here
void App::open_log()
{
	std::error_code ec;
	std::filesystem::create_directories(paths.logs, ec);
	log_path = paths.logs + "/launcher.log";
	log_file = std::fopen(log_path.c_str(), "wb");
	const int v = SDL_GetVersion();
	log_line("witch-time: %s (SDL %d.%d.%d)", WT_VERSION, SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v));
	log_line("witch-time: repo=%s data=%s", paths.repo.c_str(), paths.data.c_str());
}

void App::close_log()
{
	if (system)
		system->log_file = nullptr;
	if (log_file)
	{
		std::fclose(log_file);
		log_file = nullptr;
	}
}

void App::log_line(const char* fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	std::vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (log_file)
	{
		std::fprintf(log_file, "%s\n", buf);
		std::fflush(log_file);
	}
}

// a start that cannot go on: stderr, the log, and on Windows a message box naming the log (WITCHTIME_NO_DIALOG: none)
void App::fail(const std::string& message)
{
	std::fprintf(stderr, "witch-time: %s\n", message.c_str());
	log_line("witch-time: ERROR: %s", message.c_str());
	release_window();
	if (window)
	{
		SDL_DestroyWindow(window);
		window = nullptr;
	}
	close_log();
#ifdef _WIN32
	if (!std::getenv("WITCHTIME_NO_DIALOG"))
	{
		std::string body = message;
		if (!log_path.empty())
			body += "\n\nLog: " + log_path;
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Witch Time", body.c_str(), nullptr);
	}
#endif
}

bool App::init(int argc, char** argv)
{
	paths = Paths::find(argc, argv);
	open_log();
	for (int i = 1; i < argc; i++)
		if (!std::strcmp(argv[i], "--returned") && i + 1 < argc)
			returned_code = std::atoi(argv[i + 1]);
		else if (!std::strcmp(argv[i], "--play"))
			want_play = play_only = true;
	if (returned_code == PROGRAM_SWITCH_EXIT)
	{                                            // the game ended with nn::oe::ExecuteProgram: the program it asked for, now
		const int p = program_switch_target(paths);
		if (p >= 0)
			program = p, after_switch = want_play = true;
	}
	intro = returned_code < 0 && !want_play;
	SDL_SetAppMetadata("Witch Time", nullptr, "witchtime");
	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS))
	{
		fail(std::string("SDL cannot start: ") + SDL_GetError());
		return false;
	}
	const char* vdrv = SDL_GetCurrentVideoDriver();
	log_line("witch-time: video driver=%s", vdrv ? vdrv : "(none)");
	if (!create_window() || !create_ui())
	{
		SDL_Quit();
		return false;
	}
	SetupState st = SetupState::read(paths.build);
	dump = st.dump;
	update_pkg = st.update;
	prod_keys = st.keys;
	dump_mode = (st.dump.empty() || !st.update.empty() || is_pkg_path(st.dump)) ? 1 : 0;
	if (prod_keys.empty())
		prod_keys = find_prod_keys(paths, dump);
	for (const char* v : {"dump_mode", "dump", "update_pkg", "prod_keys"})
		model.DirtyVariable(v);
	refresh_title();
	refresh_build();
	update::check(paths);
	if (const char* t = std::getenv("WITCHTIME_TAB"))       // test aid: the settings' section
		tab = std::atoi(t) % 5, model.DirtyVariable("tab");   // (the model was made with section 0)
	if (const char* s = std::getenv("WITCHTIME_SCREEN"))    // test aid: start on another screen (setup, build, mods, settings)
		go(s);
	SDL_ShowWindow(window);
	rescale();
	return true;
}

bool App::create_window()
{
	SDL_Rect usable{0, 0, 1920, 1080};
	SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable);
	float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
	scale = scale > 0 ? scale : 1;
	int w = int(LAYOUT_W * scale), h = int(LAYOUT_H * scale);
	if (w > usable.w * 0.9f || h > usable.h * 0.9f)
	{
		float f = std::min(usable.w * 0.9f / w, usable.h * 0.9f / h);
		w = int(w * f);
		h = int(h * f);
	}
	// a Vulkan window: the game makes its own Vulkan surface on it after the launcher lets go (runtime/display.c)
#ifdef __APPLE__
	// macOS: the screens are drawn with Metal (SDL's GPU API has no Vulkan there), and the game makes a window of its own
	const SDL_WindowFlags api = SDL_WINDOW_METAL;
	const SDL_GPUShaderFormat shaders = SDL_GPU_SHADERFORMAT_MSL;
	const char* api_name = "Metal";
#else
	const SDL_WindowFlags api = SDL_WINDOW_VULKAN;
	const SDL_GPUShaderFormat shaders = SDL_GPU_SHADERFORMAT_SPIRV;
	const char* api_name = "Vulkan";
#endif
	// hidden until the GPU device and the screens are ready: a start that stops never flashes an empty window
	window = SDL_CreateWindow("Witch Time", w, h, api | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
	if (!window)
	{
		fail(std::string("no window: ") + SDL_GetError());
		return false;
	}
	SDL_SetWindowMinimumSize(window, 640, 400);
#ifdef _WIN32
	if (icon_file() != paths.ui + "/img/icon.png")   // the standard one: the program's own, which has a drawing for each size
#endif
		use_icon();
	gpu = SDL_CreateGPUDevice(shaders, false, nullptr);
	if (!gpu)
	{
		fail(std::string("no ") + api_name + " device for the launcher's screens: " + SDL_GetError() +
			"\n\nMake sure your graphics driver is up to date and supports " + api_name + ".");
		return false;
	}
	const char* gdrv = SDL_GetGPUDeviceDriver(gpu);
	log_line("witch-time: GPU driver=%s", gdrv ? gdrv : "(none)");
	if (!SDL_ClaimWindowForGPUDevice(gpu, window))
	{
		fail(std::string("cannot attach the launcher window to ") + api_name + ": " + SDL_GetError() +
			"\n\nMake sure your graphics driver is up to date and supports " + api_name + ".");
		return false;
	}
	gpu_claimed = true;
	// mailbox when there is one, as the game does (runtime/nvn_vk.c): KWin 6.8 gave a FIFO window 20 frames a second
	// (vkcube too). Mailbox does not wait for the display, so run() keeps the frames to its refresh. SDL keeps the mode
	// for the swapchain it makes again when the hidden window is shown or resized
	const bool mailbox = SDL_WindowSupportsGPUPresentMode(gpu, window, SDL_GPU_PRESENTMODE_MAILBOX) &&
		SDL_SetGPUSwapchainParameters(gpu, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, SDL_GPU_PRESENTMODE_MAILBOX);
	log_line("witch-time: present mode=%s", mailbox ? "mailbox" : "vsync");
	return true;
}

// the icon chosen in Settings (config/launcher.ini)
std::string App::icon_file() const
{
	const bool ornate = ini_get(paths.config + "/launcher.ini", "", "icon", "standard") == "ornate";
	return paths.ui + (ornate ? "/img/icon-ornate.png" : "/img/icon.png");
}

void App::use_icon()
{
#if SDL_VERSION_ATLEAST(3, 4, 0)
	if (SDL_Surface* icon = SDL_LoadPNG(icon_file().c_str()))
	{
		SDL_SetWindowIcon(window, icon);
		SDL_DestroySurface(icon);
	}
#endif
}

bool App::create_ui()
{
	// the system interface first: the renderer's shader and pipeline errors then reach launcher.log
	system = std::make_unique<SlowSystem>(window, log_file);
	Rml::SetSystemInterface(system.get());
	render = std::make_unique<UiRender>(gpu, window);
	if (!system->last_error.empty())
	{
		fail("the launcher's renderer cannot start: " + system->last_error);
		return false;
	}
	Rml::SetRenderInterface(render.get());
	Rml::SetTextInputHandler(&ime);
	Rml::Initialise();
	rml_inited = true;
	// by file, with the family named here: the files of one family do not all carry the same family name
	struct Font { const char *file, *family; Rml::Style::FontStyle style; int weight; };
	const Font fonts[] = {
		{"Marcellus-Regular.ttf", "Marcellus", Rml::Style::FontStyle::Normal, 400},
		{"SourceSans3-Regular.ttf", "Source Sans 3", Rml::Style::FontStyle::Normal, 400},
		{"SourceSans3-SemiBold.ttf", "Source Sans 3", Rml::Style::FontStyle::Normal, 600},
	};
	for (const Font& f : fonts)
	{
		SDL_IOStream* io = SDL_IOFromFile((paths.ui + "/fonts/" + f.file).c_str(), "rb");
		size_t size = 0;
		void* bytes = io ? SDL_LoadFile_IO(io, &size, true) : nullptr;
		if (!bytes)
		{
			std::fprintf(stderr, "witch-time: font %s missing\n", f.file);
			log_line("witch-time: font %s missing", f.file);
			continue;
		}
		font_data.emplace_back(static_cast<Rml::byte*>(bytes), static_cast<Rml::byte*>(bytes) + size);   // RmlUi keeps using it
		SDL_free(bytes);
		Rml::LoadFontFace({font_data.back().data(), font_data.back().size()}, f.family, f.style, Rml::Style::FontWeight(f.weight), f.weight == 400);
	}
	int pw = 0, ph = 0;
	SDL_GetWindowSizeInPixels(window, &pw, &ph);
	if (pw <= 0 || ph <= 0)                      // a hidden window may have no pixels yet
		SDL_GetWindowSize(window, &pw, &ph);
	ctx = Rml::CreateContext("main", {std::max(pw, 1), std::max(ph, 1)});
	if (!ctx)
	{
		fail("cannot create the launcher's RmlUi context");
		return false;
	}
	bind_model();
	Rml::ElementDocument* doc = ctx->LoadDocument(paths.ui + "/launcher.rml");
	if (!doc)
	{
		fail("cannot load " + paths.ui + "/launcher.rml");
		return false;
	}
	doc->Show();
	rescale();
	return true;
}

void App::bind_model()
{
	prompts_read();
	Rml::DataModelConstructor c = ctx->CreateDataModel("wt");
	if (auto h = c.RegisterStruct<CheckRow>())
	{
		h.RegisterMember("text", &CheckRow::text);
		h.RegisterMember("right", &CheckRow::right);
		h.RegisterMember("state", &CheckRow::state);
	}
	if (auto h = c.RegisterStruct<StepRow>())
	{
		h.RegisterMember("num", &StepRow::num);
		h.RegisterMember("name", &StepRow::name);
		h.RegisterMember("note", &StepRow::note);
		h.RegisterMember("right", &StepRow::right);
		h.RegisterMember("state", &StepRow::state);
	}
	if (auto h = c.RegisterStruct<ModRow>())
	{
		h.RegisterMember("name", &ModRow::name);
		h.RegisterMember("note", &ModRow::note);
		h.RegisterMember("kind", &ModRow::kind);
		h.RegisterMember("on", &ModRow::on);
	}
	if (auto h = c.RegisterStruct<MenuRow>())
	{
		h.RegisterMember("label", &MenuRow::label);
		h.RegisterMember("tag", &MenuRow::tag);
		h.RegisterMember("dim", &MenuRow::dim);
	}
	if (auto h = c.RegisterStruct<SettingRow>())
	{
		h.RegisterMember("name", &SettingRow::name);
		h.RegisterMember("note", &SettingRow::note);
		h.RegisterMember("value", &SettingRow::value);
		h.RegisterMember("index", &SettingRow::index);
		h.RegisterMember("bump", &SettingRow::bump);
		h.RegisterMember("off", &SettingRow::off);
	}
	c.RegisterArray<std::vector<CheckRow>>();
	c.RegisterArray<std::vector<StepRow>>();
	c.RegisterArray<std::vector<ModRow>>();
	c.RegisterArray<std::vector<SettingRow>>();
	c.RegisterArray<std::vector<MenuRow>>();
	c.RegisterArray<std::vector<Rml::String>>();
	c.Bind("screen", &screen);
	c.Bind("intro", &intro);
	c.Bind("built", &built);
	c.Bind("menu", &menu);
	c.Bind("version", &version);
	c.Bind("stale", &stale);
	c.Bind("hour_deg", &hour_deg);
	c.Bind("minute_deg", &minute_deg);
	c.Bind("status_bad", &status_bad);
	c.Bind("status_line", &status_line);
	c.Bind("footer_info", &footer_info);
	c.Bind("update_tag", &update_tag);
	c.Bind("dump_mode", &dump_mode);
	c.Bind("dump", &dump);
	c.Bind("update_pkg", &update_pkg);
	c.Bind("prod_keys", &prod_keys);
	c.Bind("checking", &checking);
	c.Bind("verified", &verified);
	c.Bind("move_dump", &move_dump);
	c.Bind("dump_modified", &dump_modified);
	c.Bind("accept_modified", &accept_modified);
	c.Bind("checks", &checks);
	c.Bind("building", &building);
	c.Bind("converting", &converting);
	c.Bind("progress", &progress);
	c.Bind("percent", &percent);
	c.Bind("phase", &phase);
	c.Bind("build_aside", &build_aside);
	c.Bind("build_line", &build_line);
	c.Bind("show_log", &show_log);
	c.Bind("build_error", &build_error);
	c.Bind("steps", &steps);
	c.Bind("log", &log);
	c.Bind("mods", &mods);
	c.Bind("mods_summary", &mods_summary);
	c.Bind("mods_error", &mods_error);
	c.Bind("mods_rebuild", &mods_rebuild);
	c.Bind("settings", &settings);
	c.Bind("tab", &tab);
	c.Bind("row_step", &row_step);
	c.Bind("row_pitch", &row_pitch);
	c.Bind("row_count", &row_count);
	c.Bind("leaving", &leaving);
	c.Bind("tex_note", &tex_note);
	c.Bind("tex_action", &tex_action);
	c.Bind("tex_switch", &tex_switch);
	c.Bind("tex_remove", &tex_remove);
	c.Bind("shortcut_note", &shortcut_note);
	c.Bind("vendor_note", &vendor_note);
	c.Bind("vendor_why", &vendor_why);
	c.Bind("get_dlss", &get_dlss);
	c.Bind("get_fsr4", &get_fsr4);
	c.Bind("get_xess", &get_xess);
	c.Bind("vendor_row", &vendor_row);
	// footer hints: by the label on the button, as confirm and back in handle() go
	c.BindFunc("glyph_ok", [this](Rml::Variant& v) { v = Rml::String(prompts == 4 ? "gen:glyph?n=enter&c=26222f" : prompts == 2 ? "gen:glyph?n=cross&c=26222f" : "gen:glyph?n=a&c=26222f"); });
	c.BindFunc("glyph_back", [this](Rml::Variant& v) { v = Rml::String(prompts == 4 ? "gen:glyph?n=esc&c=26222f" : prompts == 2 ? "gen:glyph?n=circle&c=26222f" : "gen:glyph?n=b&c=26222f"); });
	// the settings' sections (Q / E, the shoulder buttons) and a row's value (the arrow keys, the d-pad)
	c.BindFunc("glyph_tab_l", [this](Rml::Variant& v) { v = Rml::String(prompts == 4 ? "gen:glyph?n=key&t=Q&c=26222f" : prompts == 1 ? "gen:glyph?n=bumper&t=L&c=26222f" : prompts == 2 ? "gen:glyph?n=bumper&t=L1&c=26222f" : "gen:glyph?n=bumper&t=LB&c=26222f"); });
	c.BindFunc("glyph_tab_r", [this](Rml::Variant& v) { v = Rml::String(prompts == 4 ? "gen:glyph?n=key&t=E&c=26222f" : prompts == 1 ? "gen:glyph?n=bumper&t=R&c=26222f" : prompts == 2 ? "gen:glyph?n=bumper&t=R1&c=26222f" : "gen:glyph?n=bumper&t=RB&c=26222f"); });
	c.BindFunc("glyph_change", [this](Rml::Variant& v) { v = Rml::String(prompts == 4 ? "gen:glyph?n=arrows&c=26222f" : "gen:glyph?n=dpad&c=26222f"); });
	auto arg_int = [](const Rml::VariantList& a, size_t i) { return i < a.size() ? a[i].Get<int>() : 0; };
	c.BindEventCallback("go", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
		if (!a.empty())
			go(a[0].Get<Rml::String>());
	});
	c.BindEventCallback("play", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { want_play = true; });
	c.BindEventCallback("menu", [this, arg_int](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
		const int i = arg_int(a, 0);
		if (i < 0 || i >= int(menu.size()))
			return;
		const std::string act = menu[size_t(i)].action;
		if (act == "play")
			want_play = true;
		else if (act == "update")
		{
			if (!runner.running())
				update::start(paths);
			else
				go(job == Job::verify ? "setup" : "build");   // not over a job that runs: the job, as Play shows it
		}
		else if (act == "quit")
			running = false;
		else
			go(act == "build" && runner.running() && job == Job::verify ? "setup" : act);   // (a dump check shows on the dump screen)
	});
	c.BindEventCallback("update", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
		if (!runner.running())
			update::start(paths);
	});
	c.BindEventCallback("quit", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { running = false; });
	c.BindEventCallback("tab", [this, arg_int](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { set_tab(arg_int(a, 0)); });
	c.BindEventCallback("dump_mode", [this, arg_int](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { set_dump_mode(arg_int(a, 0)); });
	c.BindEventCallback("convert_textures", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { convert_textures(); });
	c.BindEventCallback("switch_textures", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { switch_textures(); });
	c.BindEventCallback("remove_textures", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { remove_textures(); });
	c.BindEventCallback("get_dlss", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { get_runtimes("nvidia"); });
	c.BindEventCallback("get_fsr4", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { get_runtimes("amd"); });
	c.BindEventCallback("get_xess", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { get_runtimes("intel"); });
	c.BindEventCallback("create_shortcut", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
		// the release's own witch-time(.exe) at the top, which an update keeps in place; a checkout without one: this program
		std::string top = paths.repo + "/witch-time" WT_EXE, said;
		const char* desktop = SDL_GetUserFolder(SDL_FOLDER_DESKTOP);
		create_shortcut(desktop ? desktop : "", is_program(top) ? top : paths.self, icon_file(), &said);
		shortcut_note = said;
		model.DirtyVariable("shortcut_note");
	});
	c.BindEventCallback("browse", [this, arg_int](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { browse(arg_int(a, 0)); });
	c.BindEventCallback("check_dump", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { check_dump(); });
	c.BindEventCallback("toggle_move", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
		move_dump = !move_dump;
		model.DirtyVariable("move_dump");
	});
	c.BindEventCallback("toggle_accept_modified", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
		if (runner.running())
			return;
		accept_modified = !accept_modified;
		model.DirtyVariable("accept_modified");
		check_dump();    // the verdict depends on it
	});
	c.BindEventCallback("start_build", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { start_build(); });
	c.BindEventCallback("stop_build", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { runner.stop(); });
	c.BindEventCallback("toggle_log", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
		show_log = !show_log;
		model.DirtyVariable("show_log");
	});
	c.BindEventCallback("open_mods", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
		SetupState st = SetupState::read(paths.build);
		std::string dir = st.mods_dir.empty() ? paths.mods : st.mods_dir;
		make_dir(dir);
		SDL_OpenURL(((dir[0] == '/' ? "file://" : "file:///") + dir).c_str());   // file:///C:/... on Windows
	});
	c.BindEventCallback("toggle_mod", [this, arg_int](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { toggle_mod(arg_int(a, 0)); });
	c.BindEventCallback("setting", [this, arg_int](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
		step_setting(arg_int(a, 0), arg_int(a, 1));
	});
	model = c.GetModelHandle();
}

int App::run()
{
	double drawn_at = 0;
	bool input = false;                          // since the last frame: drawn at the next refresh, not after the idle wait
	while (running)
	{
		SDL_Event ev;
		// one frame per display refresh: an animation asks RmlUi for the next frame at once, and mailbox does not wait
		const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
		const double frame = 1 / double(mode && mode->refresh_rate > 0 ? mode->refresh_rate : 60);
		const int due = std::max(0, int(std::ceil((drawn_at + frame - now_seconds()) * 1000)));
		const int wait = input || ctx->GetNextUpdateDelay() <= 0 ? due : runner.running() ? 30 : 50;
		if (SDL_WaitEventTimeout(&ev, wait))
		{
			input = true;
			handle(ev);
			while (running && SDL_PollEvent(&ev))
				handle(ev);
		}
		tick();
		std::string tag, message;    // --play waits up to 5 s for the update check: an update keeps the launcher open (play())
		if (want_play && (!play_only || after_switch || SDL_GetTicks() >= 5000 || update::state(tag, message) != update::State::checking))
		{
			want_play = false;
			play();
		}
		if (now_seconds() < drawn_at + frame)
			continue;
		drawn_at = now_seconds();
		input = false;
		draw();
	}
	if (runner.running())
		runner.stop();                       // the build resumes from this step next time
	release_window();
	if (window)
	{
		SDL_DestroyWindow(window);
		window = nullptr;
	}
	close_log();
	SDL_Quit();
	std::string tag, message;
	if (update::state(tag, message) == update::State::done)
		update::restart(paths);
	return 0;
}

// the control an element is in or is (a row around its arrows, a button), or none
static Rml::Element* control_of(Rml::Element* e)
{
	while (e && e->GetComputedValues().tab_index() != Rml::Style::TabIndex::Auto)
		e = e->GetParentNode();
	return e;
}

void App::draw()
{
	ctx->Update();
	const bool placed = want_focus;              // a screen or a tab opened: its own sound, not a move's
	if (want_focus)
	{
		want_focus = false;
		focus_first();
		ctx->Update();
	}
	if (Rml::Element* f = control_of(ctx->GetFocusElement()); f != last_focus)
	{                                            // keys, d-pad and hover all move the focus: one tick for each (issue 141)
		if (f && !placed)
			sound(0);
		last_focus = f;                          // compared only, never used: the element may be gone by then
	}
	SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu);
	if (!cmd)
	{
		if (!draw_err_logged)
			draw_err_logged = true, log_line("witch-time: SDL_AcquireGPUCommandBuffer failed: %s", SDL_GetError());
		return;
	}
	SDL_GPUTexture* target = nullptr;
	Uint32 w = 0, h = 0;
	const bool ok = SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &target, &w, &h);
	if (!ok || !target)
	{                                            // no target alone is no error: the window is hidden or minimised
		if (!ok && !draw_err_logged)
			draw_err_logged = true, log_line("witch-time: SDL_WaitAndAcquireGPUSwapchainTexture failed: %s", SDL_GetError());
		SDL_CancelGPUCommandBuffer(cmd);
		return;
	}
	SDL_GPUColorTargetInfo clear{};
	clear.texture = target;
	clear.clear_color = {238 / 255.f, 237 / 255.f, 242 / 255.f, 1};   // pearl, the screens' ground
	clear.load_op = SDL_GPU_LOADOP_CLEAR;
	clear.store_op = SDL_GPU_STOREOP_STORE;
	if (SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &clear, 1, nullptr))
		SDL_EndGPURenderPass(pass);
	render->BeginFrame(cmd, target, w, h);
	ctx->Render();
	render->EndFrame();
	SDL_SubmitGPUCommandBuffer(cmd);
}

void App::rescale()
{
	int pw = 0, ph = 0;
	SDL_GetWindowSizeInPixels(window, &pw, &ph);
	if (pw <= 0 || ph <= 0)
		return;
	ctx->SetDimensions({pw, ph});
	// the screens are laid out for 1280 x 800 dp and grow and shrink with the window, as a game's menus do
	ctx->SetDensityIndependentPixelRatio(std::max(0.25f, std::min(pw / LAYOUT_W, ph / LAYOUT_H)));
}

void App::focus_first()
{
	Rml::ElementDocument* doc = ctx->GetDocument(0);
	if (!doc)
		return;
	Rml::ElementList list;
	doc->GetElementsByClassName(list, "autofocus");                // the other screens' are there too, hidden (data-if)
	for (Rml::Element* e : list)
		if (e->IsVisible(true) && e->Focus(true))
			return;
}

// ---------------------------------------------------------------------------------------------------- input
void App::prompts_read()
{
	const std::string shown = ini_get(paths.config + "/controllers.ini", "general", "button_prompts", "auto");
	const int f = shown == "switch" ? 1 : shown == "playstation" ? 2 : shown == "xbox" ? 3 : shown == "keyboard" ? 4 : 0;
	prompts_fixed = false;
	if (f)
		prompts_use(f);
	else if (!pads.empty())
		prompts_use(pads.back());
	else
		prompts_use(4);
	prompts_fixed = f != 0;
}

void App::prompts_use(int family)
{
	if (prompts_fixed || family == prompts)
		return;
	prompts = family;
	if (model)
	{
		for (const char* g : {"glyph_ok", "glyph_back", "glyph_tab_l", "glyph_tab_r", "glyph_change"})
			model.DirtyVariable(g);
	}
}

void App::prompts_use(SDL_Gamepad* pad)
{
	if (!pad)
		return;
	const SDL_GamepadType t = SDL_GetGamepadType(pad);
	if (t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5)
		prompts_use(2);
	else if (t == SDL_GAMEPAD_TYPE_XBOX360 || t == SDL_GAMEPAD_TYPE_XBOXONE)
		prompts_use(3);
	else if (t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT
		|| t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR
		|| t == SDL_GAMEPAD_TYPE_GAMECUBE)
		prompts_use(1);
	else
	{
		const SDL_GamepadButtonLabel south = SDL_GetGamepadButtonLabel(pad, SDL_GAMEPAD_BUTTON_SOUTH);
		prompts_use(south == SDL_GAMEPAD_BUTTON_LABEL_CROSS ? 2
			: south == SDL_GAMEPAD_BUTTON_LABEL_A ? 3 : 1);
	}
}

static bool is_nav_key(Rml::Input::KeyIdentifier k)
{
	using namespace Rml::Input;
	return k == KI_RETURN || k == KI_ESCAPE || k == KI_UP || k == KI_DOWN
		|| k == KI_LEFT || k == KI_RIGHT || k == KI_Q || k == KI_E;
}

void App::handle(SDL_Event& ev)
{
	switch (ev.type)
	{
	case SDL_EVENT_QUIT: running = false; return;
	case SDL_EVENT_GAMEPAD_ADDED:
		if (SDL_Gamepad* p = SDL_OpenGamepad(ev.gdevice.which))
		{
			pads.push_back(p);
			prompts_use(p);
		}
		refresh_title();
		return;
	case SDL_EVENT_GAMEPAD_REMOVED:
		for (auto it = pads.begin(); it != pads.end();)
			it = SDL_GetGamepadID(*it) == ev.gdevice.which ? (SDL_CloseGamepad(*it), pads.erase(it)) : it + 1;
		if (pads.empty())
			prompts_use(4);
		refresh_title();
		return;
	case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
	{
		SDL_Gamepad* pad = SDL_GetGamepadFromID(ev.gbutton.which);
		prompts_use(pad);
		auto button = SDL_GamepadButton(ev.gbutton.button);
		SDL_GamepadButtonLabel label = pad ? SDL_GetGamepadButtonLabel(pad, button) : SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
		using namespace Rml::Input;
		KeyIdentifier k = KI_UNKNOWN;
		// confirm and back by what the button says on it: A / cross, B / circle (A is on the right on a Nintendo pad)
		if (label == SDL_GAMEPAD_BUTTON_LABEL_A || label == SDL_GAMEPAD_BUTTON_LABEL_CROSS)
			k = KI_RETURN;
		else if (label == SDL_GAMEPAD_BUTTON_LABEL_B || label == SDL_GAMEPAD_BUTTON_LABEL_CIRCLE)
			k = KI_ESCAPE;
		else if (button == SDL_GAMEPAD_BUTTON_DPAD_UP)
			k = KI_UP;
		else if (button == SDL_GAMEPAD_BUTTON_DPAD_DOWN)
			k = KI_DOWN;
		else if (button == SDL_GAMEPAD_BUTTON_DPAD_LEFT)
			k = KI_LEFT;
		else if (button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT)
			k = KI_RIGHT;
		else if (button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)
			k = KI_Q;
		else if (button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)
			k = KI_E;
		if (k == KI_UNKNOWN)
			return;
		// Steam Deck / Steam Input can mirror one press across Steam Virtual Gamepad + physical HIDAPI pad, or
		// across HIDAPI gamepad + Desktop keyboard chords: suppress the duplicate from another source within 60 ms.
		const Uint64 now = SDL_GetTicks();
		if (k == last_nav_key && now - last_nav_ms < 60 && (!last_nav_from_pad || last_nav_pad != ev.gbutton.which))
			return;
		last_nav_key = k;
		last_nav_ms = now;
		last_nav_pad = ev.gbutton.which;
		last_nav_from_pad = true;
		if (k == KI_ESCAPE)
			back();
		else
			key(k);
		return;
	}
	case SDL_EVENT_GAMEPAD_AXIS_MOTION:
		if (std::abs(int(ev.gaxis.value)) > 16384)            // past half, as the game: a drifting stick is not use
			prompts_use(SDL_GetGamepadFromID(ev.gaxis.which));
		return;
	case SDL_EVENT_MOUSE_BUTTON_DOWN:
		prompts_use(4);
		if (ev.button.button == SDL_BUTTON_LEFT && hint_click(ev.button.x * SDL_GetWindowPixelDensity(window)))
			return;
		break;
	case SDL_EVENT_KEY_DOWN:
	{
		Rml::Element* f = ctx->GetFocusElement();
		const bool in_input = f && f->GetTagName() == "input";
		Rml::Input::KeyIdentifier k = RmlSDL::ConvertKey(int(ev.key.key));
		const Uint64 now = SDL_GetTicks();
		if (!in_input && is_nav_key(k))
		{
			if (k == last_nav_key && last_nav_from_pad && now - last_nav_ms < 60)
				return;
			last_nav_key = k;
			last_nav_ms = now;
			last_nav_pad = 0;
			last_nav_from_pad = false;
		}
		prompts_use(4);
		if (in_input)
			typed = true;                        // keys into the dump folder's box: the mouse leaves its focus there (hover_focus)
		if (k == Rml::Input::KI_ESCAPE)
		{
			back();
			return;
		}
		if (key(k))
			return;
		break;
	}
	default: break;
	}
	RmlSDL::InputEventHandler(ctx, window, ev);
	if (ev.type == SDL_EVENT_MOUSE_MOTION)
		hover_focus();
	// a click into the dump folder's box, or an IME's text, is using it too: the mouse leaves its focus there
	if (Rml::Element* f = ctx->GetFocusElement(); (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN || ev.type == SDL_EVENT_TEXT_INPUT) && f && f->GetTagName() == "input")
	{
		typed = true;
		if (ev.type == SDL_EVENT_TEXT_INPUT && screen == "setup" && verified)
		{
			verified = false;
			model.DirtyVariable("verified");
		}
	}
	if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || ev.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED)
		rescale();
}

// a click on a hint of the bottom row presses its key (issue 197). RmlUi never sees the click: it would move the focus
// to the hint, and the keys act on the focused control. x: the pointer, in the context's pixels.
bool App::hint_click(float x)
{
	Rml::Element* e = ctx->GetHoverElement();
	while (e && !e->HasAttribute("key"))
		e = e->GetParentNode();
	if (!e)
		return false;
	using namespace Rml::Input;
	const Rml::String k = e->GetAttribute<Rml::String>("key", "");
	if (k == "back")
		back();
	else if (k == "change")                      // one glyph for both ways: its left half steps back, the rest (and the word) on
	{
		Rml::Element* g = e->GetFirstChild();
		key(g && x < g->GetAbsoluteOffset(Rml::BoxArea::Border).x + g->GetOffsetWidth() / 2 ? KI_LEFT : KI_RIGHT);
	}
	else
		key(k == "q" ? KI_Q : k == "e" ? KI_E : KI_RETURN);
	return true;
}

// the control under the mouse takes the focus (not shown as the keys' focus), so one row is lit, not the hovered one and
// the one the keys left, and the keys go on from where the mouse is. Not once the dump folder's box is in use (typed).
void App::hover_focus()
{
	Rml::Element* h = control_of(ctx->GetHoverElement());
	Rml::Element* f = control_of(ctx->GetFocusElement());
	if (h && h != f && h->IsVisible(true) && h->GetTagName() != "input" && !(typed && f && f->GetTagName() == "input"))
		h->Focus(false);
}

// keys with a meaning of their own here; true when used. The rest go to RmlUi (arrows move the focus: `nav`).
bool App::key(Rml::Input::KeyIdentifier k)
{
	using namespace Rml::Input;
	Rml::Element* focus = ctx->GetFocusElement();
	// a click focuses what is under the pointer (a row's arrow, a switch's knob): the keys act for the control around it
	Rml::Element* control = focus;
	while (control && control->GetComputedValues().tab_index() != Rml::Style::TabIndex::Auto)
		control = control->GetParentNode();
	// a focused button that data-if hid (Stop when the build ends) leaves the focus on its parent, in no control: the keys
	// that move or press take it back, to the other button of the converted textures' row (its Remove hid itself, or its
	// words were clicked), else to the screen's first control
	if (!control || !control->IsVisible(true))
	{
		if (k == KI_UP || k == KI_DOWN || k == KI_RETURN || k == KI_NUMPADENTER)
		{
			Rml::Element* row = focus;
			while (row && !row->IsClassSet("tex"))
				row = row->GetParentNode();
			Rml::ElementList side;
			if (row)
				row->GetElementsByClassName(side, "side");
			for (Rml::Element* e : side)
				if (e->IsVisible(true) && e->Focus(true))
					return true;
			focus_first();
			return true;
		}
		focus = control = nullptr;
	}
	bool editing = focus && focus->GetTagName() == "input";
	if ((k == KI_RETURN || k == KI_NUMPADENTER) && focus && !editing && focus != ctx->GetDocument(0))
	{
		focus->Click();
		return true;
	}
	if ((k == KI_LEFT || k == KI_RIGHT) && control && control->IsClassSet("side"))     // buttons side by side in a row
	{
		Rml::Element* e = control;
		do
			e = k == KI_LEFT ? e->GetPreviousSibling() : e->GetNextSibling();
		while (e && !(e->IsClassSet("side") && e->IsVisible(true)));
		if (e)
			e->Focus(true);
		return true;
	}
	if ((k == KI_Q || k == KI_E) && screen == "settings" && !editing)
	{
		set_tab(tab + (k == KI_Q ? -1 : 1));
		return true;
	}
	if ((k == KI_Q || k == KI_E) && screen == "setup" && !editing)
	{
		set_dump_mode(dump_mode == 0 ? 1 : 0);
		return true;
	}
	if ((k == KI_LEFT || k == KI_RIGHT) && control && control->IsClassSet("setting"))
	{
		step_setting(std::atoi(control->GetAttribute<Rml::String>("index", "0").c_str()), k == KI_LEFT ? -1 : 1);
		return true;
	}
	ctx->ProcessKeyDown(k, RmlSDL::GetKeyModifierState());
	ctx->ProcessKeyUp(k, RmlSDL::GetKeyModifierState());
	return true;
}

void App::back()
{
	Rml::Element* focus = ctx->GetFocusElement();
	if (focus && focus->GetTagName() == "input")
	{
		focus->Blur();
		return;
	}
	if (screen != "title")
		go("title");
}

// ---------------------------------------------------------------------------------------------------- screens
void App::go(const Rml::String& to)
{
	if (to != screen && !screen.empty() && !std::getenv("WITCHTIME_SCREEN"))
	{                                      // the screen on show leaves first (its animations); tick() opens the next one
		next_screen = to;
		if (!leaving)
			sound(to == "title" ? 2 : 1);
		if (!leaving) { leaving = true; leave_at = system->GetElapsedTime(); model.DirtyVariable("leaving"); }
		return;
	}
	go_now(to);
}
void App::go_now(const Rml::String& to)
{
	leaving = false;
	typed = false;
	model.DirtyVariable("leaving");
	screen = to;
	if (to != "title" && intro)
		intro = false, model.DirtyVariable("intro");
	if (to == "title")
		refresh_title();
	else if (to == "mods")
		refresh_mods();
	else if (to == "settings")
		refresh_settings();
	else if (to == "build")
		refresh_build();
	model.DirtyVariable("screen");
	want_focus = true;
}

void App::refresh_title()
{
	built = file_exists(paths.build + "/" + GAME_EXE) && file_exists(paths.build + "/" + GAME_LIB) &&
		file_exists(paths.repo + "/targets/exefs/main.elf");
	std::string built_version;
	std::getline(std::ifstream(paths.build + "/" BUILT_VERSION), built_version);
	// the game is built on the player's PC, so new launcher files (auto-update or unpacked by hand) leave an old game in build/ [issue 22]
	// CI test builds ("dev-<sha>") are packaged like releases too; only a local source build ("dev build") skips the check [issue 182]
	stale = built && std::strcmp(WT_VERSION, "dev build") != 0 && built_version != WT_VERSION;
	status_bad = false;
	std::string tag, message;
	const update::State us = update::state(tag, message);
	update_tag = us == update::State::available || us == update::State::failed ? tag : "";
	// the message band: one sentence on where things stand
	std::string when_built;
	if (built)
	{
		struct stat st;
		char when[64] = "";
		if (stat((paths.build + "/" + GAME_LIB).c_str(), &st) == 0)
			if (const std::tm* tm = std::localtime(&st.st_mtime))
				std::strftime(when, sizeof when, "%e %b", tm);
		when_built = when[0] == ' ' ? when + 1 : when;
	}
	if (us == update::State::working)
	{
		status_line = message;
	}
	else if (us == update::State::failed)
	{
		status_bad = true;
		status_line = message;
	}
	else if (runner.running() && (job == Job::build || (job == Job::textures && !stale)))
	{
		status_line = job == Job::textures ? "Converting textures. Play stops it and starts the game."
			: built ? "Building. Play shows how far it is." : "Building. Close the window any time; it resumes.";
	}
	else if (stale)
	{
		status_line = "Now " WT_VERSION ". Rebuild before you play.";
	}
	else if (returned_code > 0)
	{
		status_bad = true;
		status_line = "The game stopped with exit code " + std::to_string(returned_code) + ". Its log is in build/run.";
	}
	else if (built && us == update::State::available)
	{
		status_line = tag + " is out. Update installs it; Play starts this version.";
	}
	else if (built)
	{
		status_line = "Ready to play.";
	}
	else
	{
		status_line = "Set up the build to play.";
	}
	int mods_on = 0;
	const SetupState st = SetupState::read(paths.build);
	std::string mods_err;
	for (const ModEntry& m : list_mods(paths, st.mods_dir.empty() ? paths.mods : st.mods_dir, mods_err))
		mods_on += m.on;
	footer_info = std::string(WT_VERSION) + (pads.empty() ? " · Keyboard and mouse" : " · Controller connected");
	if (built)
	{
		footer_info += " · Built " + when_built;
		if (mods_on)
			footer_info += ", " + std::to_string(mods_on) + (mods_on == 1 ? " mod on" : " mods on");
	}
	version = WT_VERSION;
	// the staircase of bars
	menu.clear();
	if (built)
		menu.push_back({"Play", "", "play", false});
	else
		menu.push_back({"Set up", "", "setup", false});
	if (!update_tag.empty() && us != update::State::working)
		menu.push_back({"Update", update_tag, "update", false});
	menu.push_back({"Mods", "", "mods", false});
	menu.push_back({"Settings", "", "settings", false});
	if (built)
	{
		menu.push_back({"Rebuild", "", "build", false});
		menu.push_back({"Change dump", "", "setup", false});
	}
	menu.push_back({"Quit", "", "quit", true});
	model.DirtyVariable("built");
	model.DirtyVariable("stale");
	model.DirtyVariable("status_bad");
	model.DirtyVariable("status_line");
	model.DirtyVariable("footer_info");
	model.DirtyVariable("update_tag");
	model.DirtyVariable("menu");
	model.DirtyVariable("version");
}

void App::refresh_build()
{
	if (job == Job::textures && runner.running())
	{
		building = true;
		converting = true;
		progress = runner.to_compile > 0 ? float(runner.compiled) / float(runner.to_compile) : 0;
		percent = int(progress * 100 + .5f);
		phase = "converting textures";
		build_aside = "archive " + std::to_string(runner.compiled) + " of " + std::to_string(runner.to_compile) + " · " + minutes(now_seconds() - runner.started_at) + " so far";
		build_line = stale ? "Converting textures. Stop it to rebuild; Settings goes on with it later."
			: "Converting textures. Play stops it; Settings goes on with it later.";
		log.clear();
		for (size_t i = runner.lines.size() > 6 ? runner.lines.size() - 6 : 0; i < runner.lines.size(); i++)
			log.push_back(runner.lines[i]);
		for (const char* v : {"progress", "percent", "building", "converting", "phase", "build_aside", "build_line", "log", "build_error"})
			model.DirtyVariable(v);
		return;
	}
	const SetupState st = SetupState::read(paths.build);
	const auto& all = BuildRunner::steps();
	const bool run = job == Job::build && runner.running();
	const int cur = run ? step_index(runner.current) : -1;
	auto is_done = [&](const std::string& s) {
		const bool ran = std::find(runner.done.begin(), runner.done.end(), s) != runner.done.end();
		if (run)
			return cur >= 0 ? step_index(s) < cur : ran;
		return st.has(s) || ran;
	};
	progress = 0;
	for (const std::string& s : all)
		if (is_done(s))
			progress += weight(s);
	if (run && (runner.current == "compile" || runner.current == "convert") && runner.to_compile > 0)
		progress += weight(runner.current) * runner.compiled / runner.to_compile;
	const bool complete = !run && std::all_of(all.begin(), all.end(), is_done);
	if (complete)
		progress = 1;
	progress = std::clamp(progress, 0.f, 1.f);
	percent = int(progress * 100 + .5f);

	steps.clear();
	for (const Group& g : groups())
	{
		StepRow r{g.num, g.name, g.note, "", "wait"};
		bool all_done = std::all_of(g.steps.begin(), g.steps.end(), is_done);
		bool here = run && std::find(g.steps.begin(), g.steps.end(), runner.current) != g.steps.end();
		bool failed = !run && std::find(g.steps.begin(), g.steps.end(), runner.failed) != g.steps.end();
		if (failed)
		{
			r.state = "fail";
			r.right = "Stopped";
		}
		else if (here)
		{
			r.state = "run";
			if ((runner.current == "compile" || runner.current == "convert") && runner.to_compile > 0)
				r.note = std::to_string(runner.compiled) + " of " + std::to_string(runner.to_compile) + " files";
			r.right = phase_of(runner.current);
		}
		else if (all_done)
		{
			r.state = "done";
			std::string t;
			for (const std::string& s : g.steps)
				if (runner.took.count(s))
					t = runner.took.at(s);
			r.right = g.steps.size() == 1 && !t.empty() ? t : "Done";
		}
		else
			r.right = run ? "Next" : "";
		steps.push_back(r);
	}
	if (const char* d = std::getenv("WITCHTIME_BUILD_DEMO"))     // test aid: the first n stages done, the next running
	{
		const int n = std::atoi(d);
		for (int i = 0; i < int(steps.size()); i++)
			steps[i].state = i < n ? "done" : i == n ? "run" : "wait";
		progress = std::clamp(float(n) / float(steps.size()) + 0.1f, 0.f, 1.f);
		percent = int(progress * 100 + .5f);
	}
	building = run;
	converting = false;
	phase = run ? phase_of(runner.current) : complete ? "ready" : !runner.failed.empty() ? "stopped" : progress > 0 ? "paused" : "not started";
	build_aside = run ? "step " + std::to_string(std::max(cur, 0) + 1) + " of " + std::to_string(BuildRunner::steps().size()) + " · " + minutes(now_seconds() - runner.started_at) + " so far" : phase;
	if (run)
	{
		std::string doing = phase_of(runner.current);
		doing[0] = char(std::toupper(static_cast<unsigned char>(doing[0])));
		if ((runner.current == "compile" || runner.current == "convert") && runner.to_compile > 0)
			doing += " " + std::to_string(runner.compiled) + " of " + std::to_string(runner.to_compile) + " files";
		build_line = doing + ". Close the window any time; it resumes.";
	}
	else
		build_line = complete ? (stale ? "Built by an older version. Rebuild to play." : "Built from your dump. Ready to play.")
			: !runner.failed.empty() ? "The build stopped. Show the log to see why, then build again." :
			progress > 0 ? "Paused part way. Build to go on from where it stopped." : "Not built yet.";
	log.clear();
	if (job == Job::build || !runner.lines.empty())
		for (size_t i = runner.lines.size() > 6 ? runner.lines.size() - 6 : 0; i < runner.lines.size(); i++)
			log.push_back(runner.lines[i]);
	for (const char* v : {"progress", "percent", "steps", "building", "converting", "phase", "build_aside", "build_line", "log", "build_error"})
		model.DirtyVariable(v);
}

void App::refresh_mods()
{
	SetupState st = SetupState::read(paths.build);
	std::string error;
	mod_entries = list_mods(paths, st.mods_dir.empty() ? paths.mods : st.mods_dir, error);
	mods.clear();
	int on = 0, code_on = 0;
	for (const ModEntry& m : mod_entries)
	{
		mods.push_back({m.label, m.note.empty() ? (m.code ? (m.live ? (m.data ? "Code patches and data files, switched in the game too" : "Code patches, switched in the game too")
			: (m.data ? "Code patches and data files" : "Code patches")) : "Data files, read at start") : m.note,
			m.builtin ? "BUILT-IN" : m.code ? (m.data ? "CODE + DATA" : "CODE") : "DATA", m.on});
		on += m.on;
		code_on += m.on && m.code;
	}
	mods_error = error;
	mods_summary = mods.empty() ? "No mods found." : std::to_string(on) + (on == 1 ? " mod on, " : " mods on, ") + std::to_string(code_on) +
		" of them in code. A code mod built in once also switches in the game (PC Settings, Mods); others rebuild part of the game. No achievements while a code mod is on.";
	for (const char* v : {"mods", "mods_error", "mods_summary", "mods_rebuild"})
		model.DirtyVariable(v);
}

void App::toggle_mod(int index)
{
	if (index < 0 || index >= int(mod_entries.size()))
		return;
	ModEntry& m = mod_entries[size_t(index)];
	m.on = !m.on;
	ini_set(paths.config + "/mods.ini", "mods", m.key, m.on ? "on" : "off");
	if (m.code && !m.live)
		mods_rebuild = true;
	refresh_mods();
	sound(0);
}

// bumped: the row just changed, the only one whose value nudges. RmlUi starts an element's animations again whenever a
// data view that names them is run (its "same value?" test never passes for 'animation'), so only what changed is
// marked dirty here: the rows' way in names tab and row_count, and those are left alone when a value changes.
void App::refresh_settings(int bumped)
{
	for (int n = 0; n < 64; n++)
		if (n != bumped)
			bump_count[n] = 0;
	settings.clear();
	const auto& defs = setting_defs();
	for (size_t n = 0; n < defs.size(); n++)
	{
		const SettingDef& d = defs[n];
		if (d.tab != tab)
			continue;
		std::string v = read_setting(paths.config, d);
		int i = option_index(d, v);
		const int b = n < 64 ? bump_count[n] : 0;   // the value nudges the way it went; two names a direction, so a second change the same way starts it again
		std::string shown = i >= 0 ? d.options[size_t(i)].second : v;
		if (i < 0 && !std::strcmp(d.key, "frame_rate"))
		{                                            // a rate typed into graphics.ini, as the game reads it (gfx_options.c: 30 .. 960)
			char* e = nullptr;
			long fps = std::strtol(v.c_str(), &e, 10);
			if (e != v.c_str() && !*e)
				shown = std::to_string(std::clamp(fps, 30L, 960L)) + " fps";
		}
		if (i >= 0 && !std::strcmp(d.key, "resolution_scale") && ini_get(paths.config + "/graphics.ini", "", "console_mode", "docked") == "handheld")
			shown = std::to_string(int(std::atof(v.c_str()) * 496 + 0.5)) + "p";   // the names are docked heights; handheld scenes are 496 high
		settings.push_back({d.name, d.note, shown, int(n),
			b == 0 ? Rml::String("none") : Rml::String("0.25s cubic-out bump-") + (b < 0 ? "l" : "r") + (std::abs(b) % 2 ? "-a" : "-b"), setting_off(paths.config, d)});
	}
	// the staircase: every row steps right by the diagonal's own slope (22 degrees), so the slivers at the
	// rows' left ends join into one line beside the rule. Tabs past 11 rows tighten their pitch so the last row clears the band.
	const int total_rows = int(settings.size()) + (tab == 1 || tab == 4 || (tab == 2 && vendor_row) ? 1 : 0);
	row_pitch = total_rows > 11 ? 556.f / float(total_rows) : 50.f;
	row_step = row_pitch * 0.4040f;
	model.DirtyVariable("settings");
	if (row_count != int(settings.size()))
	{
		row_count = int(settings.size());
		model.DirtyVariable("row_count");
	}
	model.DirtyVariable("row_step");
	model.DirtyVariable("row_pitch");

	// #54: what the converted textures would cost, before they cost it
	namespace fs = std::filesystem;
	const std::string dir = paths.build + "/cache/bc7";
	std::error_code ec;
	const double used = folder_bytes(dir), need = TEX_NEED;
	const double room = double(fs::space(paths.build, ec).available);
	const bool complete = file_exists(dir + "/complete");
	// #136: off keeps the folder (on a hard disk its reads starve the game's own loading); the game reads the key at its start
	const bool on = ini_get(paths.config + "/graphics.ini", "", "bc7_textures", "on") == "on";
	char note[320];
	if (complete && !on)
		std::snprintf(note, sizeof note, "Turned off: %.1f GB kept in build/cache/bc7, and the game decodes textures as it comes to them. Turn them on for a sharper picture and less CPU work.", used / 1e9);
	else if (complete)
		std::snprintf(note, sizeof note, "In use: %.1f GB in build/cache/bc7. On a hard disk they can freeze cutscenes: turn them off there. Remove them to get the space back.", used / 1e9);
	else if (room + used < need)
		std::snprintf(note, sizeof note, "Needs about %.0f GB free on this drive, and it has %.1f GB.", need / 1e9, room / 1e9);
	else if (used > 0)
		std::snprintf(note, sizeof note, "Stopped part way, %.1f GB so far of about 16 GB. Continue, or remove them.", used / 1e9);
	else
		std::snprintf(note, sizeof note, "Normally made after a build. Takes about 16 GB of disk (%.0f GB free), 16 minutes on 4 cores, roughly 33 on a Steam Deck. Less CPU work while playing, a sharper picture.", room / 1e9);
	tex_note = note;
	tex_action = !built || complete || room + used < need ? "" : used > 0 ? "Continue" : "Convert";
	tex_remove = used > 0;
	tex_switch = !complete ? "" : on ? "Turn off" : "Turn on";
	for (const char* v : {"tex_note", "tex_action", "tex_remove", "tex_switch"})
		model.DirtyVariable(v);

	// DLSS on Windows and Linux, FSR 4 and XeSS on Windows (wtbuild runtimes has their files)
	VendorFetch& vf = vendor_fetch();
	int gen;    // taken before the files are looked at: a download ending after that is shown at the next tick
	{
		std::lock_guard<std::mutex> l(vf.m);
		gen = vf.gen;
	}
#if defined(_WIN32) || (defined(__linux__) && defined(__x86_64__))
	vendor_row = true;
	const bool dlss = has_dlss(paths.repo);
#else
	const bool dlss = true;
#endif
#ifdef _WIN32
	// (frame generation's amd_fidelityfx_framegeneration_vk.dll is optional, as nvngx_dlssg.dll is for DLSS)
	const bool fsr4 = file_exists(paths.repo + "/amd_fidelityfx_loader_vk.dll") && file_exists(paths.repo + "/amd_fidelityfx_upscaler_vk.dll");
	const bool xess = file_exists(paths.repo + "/libxess.dll");
	std::string ready_s;
	for (const auto& h : {std::make_pair(dlss, "DLSS"), std::make_pair(fsr4, "FSR 4"), std::make_pair(xess, "XeSS")})
		if (h.first)
			ready_s += (ready_s.empty() ? "" : ", ") + std::string(h.second);
	ready_s = ready_s.empty() ? "Not downloaded" : ready_s + (dlss && fsr4 && xess ? ": all ready" : " ready, the rest not downloaded");
	const char* ready = ready_s.c_str();
#else
	const bool fsr4 = true, xess = true;
	const char* ready = dlss ? "DLSS is ready" : "Not downloaded";
#endif
	std::lock_guard<std::mutex> l(vf.m);
	vendor_seen = gen;
	get_dlss = !vf.busy && !dlss;
	get_fsr4 = !vf.busy && !fsr4;
	get_xess = !vf.busy && !xess;
	const bool failed = !vf.busy && !vf.said.empty() && (!dlss || !fsr4 || !xess);
	vendor_why = failed ? vf.said : "";        // the whole reason, in the lead block that wraps; the row's note is one line
	vendor_note = vf.busy ? "Downloading…" : failed ? "Not downloaded: the reason is on the left" : ready;
	for (const char* v : {"vendor_note", "vendor_why", "get_dlss", "get_fsr4", "get_xess", "vendor_row"})
		model.DirtyVariable(v);
}

// Get DLSS / Get FSR 4 / Get XeSS: the player accepted that vendor's licence (the Upscaling tab names it beside the button)
void App::get_runtimes(const char* vendor)
{
	std::vector<std::string> argv = build_command(paths.repo, "runtimes");
	VendorFetch& vf = vendor_fetch();
	{
		std::lock_guard<std::mutex> l(vf.m);
		if (vf.busy)
			return;
		vf.gen++;
		vf.said = argv.empty() ? NO_BUILD_TOOL : "";
		vf.busy = !argv.empty();
	}
	if (argv.empty())
	{
		refresh_settings();    // (after the lock: it takes it too)
		return;
	}
	argv.insert(argv.end(), {"--accept-licenses", vendor});
	std::thread([argv, repo = paths.repo] {
		int code = -1;
		std::string out = run_capture(argv, repo, &code);
		out.erase(out.find_last_not_of("\r\n") + 1);
		std::string last = out.substr(out.find_last_of('\n') + 1);    // npos + 1 = 0: the whole of a one-line answer
		if (last.rfind("runtimes: ", 0) == 0)
			last = last.substr(10);
		VendorFetch& f = vendor_fetch();
		std::lock_guard<std::mutex> l(f.m);
		f.busy = false;
		// exit 0 with "left as it is" (tools/wtbuild/src/runtimes.rs fetch_vendor): the player's own copy stays, and the row says why nothing came
		f.said = code ? (last.empty() ? "The download did not start" : last) : last.find("left as it is") != std::string::npos ? last : "";
		f.gen++;
	}).detach();
	refresh_settings();
	sound(0);
}

void App::set_tab(int t)
{
	tab = (t + 5) % 5;
	model.DirtyVariable("tab");
	refresh_settings();
	want_focus = true;
	sound(0);
}

void App::step_setting(int index, int dir)
{
	const auto& defs = setting_defs();
	if (index < 0 || index >= int(defs.size()))
		return;
	const SettingDef& d = defs[size_t(index)];
	if (setting_off(paths.config, d))
		return;
	write_setting(paths.config, d, d.options[size_t(next_option(d, read_setting(paths.config, d), dir))].first);
	if (index < 64)                        // the value nudges the way it went (the row's animation name changes with each count)
		bump_count[index] = (std::abs(bump_count[index]) + 1) * (dir < 0 ? -1 : 1);
	refresh_settings(index);
	prompts_read();
	if (!std::strcmp(d.key, "icon"))
		use_icon();
	sound(0);                              // (after the write: switching the sounds on ticks, off does not)
}

// ---------------------------------------------------------------------------------------------------- sounds
// Navigation sounds (issue 141), made here: nothing of the game's, no file. One or two sine notes that die away,
// f2 (0: none) 60 ms after f1; 48 kHz mono.
static std::vector<float> blip(float f1, float f2)
{
	const int rate = 48000, n = rate * (f2 > 0 ? 220 : 90) / 1000;
	std::vector<float> s(static_cast<size_t>(n));
	auto note = [](float f, float t) {           // 2 ms in (no click), then the decay
		return t <= 0 ? 0 : 0.14f * std::sin(6.2831853f * f * t) * std::exp(-t * 45) * std::min(1.f, t * 500);
	};
	for (int i = 0; i < n; i++)
		s[static_cast<size_t>(i)] = note(f1, float(i) / rate) + (f2 > 0 ? note(f2, float(i) / rate - 0.06f) : 0);
	return s;
}
// which: 0 a move or a change, 1 a screen opens, 2 back to the title
void App::sound(int which)
{
	if (ini_get(paths.config + "/launcher.ini", "", "sounds", "on") != "on" || sound_failed)
		return;
	if (!sound_stream)
	{                                            // opened at the first sound: a launcher that only starts the game opens none
		const SDL_AudioSpec spec = {SDL_AUDIO_F32, 1, 48000};
		bool up = false;
#ifdef __linux__
		SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "pulseaudio");   // as the game does (runtime/plat_audio_sdl.c audio_init, issue 235)
		if (!(up = SDL_InitSubSystem(SDL_INIT_AUDIO)))
			SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);            // no PulseAudio server: SDL's own order
#endif
		if (!(up || SDL_InitSubSystem(SDL_INIT_AUDIO)) || !(sound_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr)))
		{
			sound_failed = true;                 // no audio device: silent, and not tried at every move
			return;
		}
		SDL_ResumeAudioStreamDevice(sound_stream);
	}
	static const std::vector<float> sounds[3] = {blip(1320, 0), blip(880, 1320), blip(1320, 880)};
	const std::vector<float>& s = sounds[which];
	SDL_ClearAudioStream(sound_stream);          // the newest replaces the last: a sweep over the menu does not pile up
	SDL_PutAudioStreamData(sound_stream, s.data(), int(s.size() * sizeof(float)));
	SDL_FlushAudioStream(sound_stream);
}
// before the game: its audio starts from the state it always did (Linux: this process; Windows: no device held behind it)
void App::close_sound()
{
	if (!sound_stream)
		return;
	SDL_DestroyAudioStream(sound_stream);
	sound_stream = nullptr;
	SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void App::convert_textures()
{
	if (runner.running() || !built)
		return;
	ini_set(paths.config + "/graphics.ini", "", "bc7_textures", "on");
	build_error.clear();
	if (runner.start(paths.repo, {}, "textures"))
		job = Job::textures;
	else
		build_error = start_error(paths.repo);
	go("build");
}

void App::switch_textures()
{
	const std::string ini = paths.config + "/graphics.ini";
	ini_set(ini, "", "bc7_textures", ini_get(ini, "", "bc7_textures", "on") == "on" ? "off" : "on");
	refresh_settings();
}

void App::remove_textures()
{
	if (runner.running())
		return;
	ini_set(paths.config + "/graphics.ini", "", "bc7_textures", "off");
	std::error_code ec;
	std::filesystem::remove_all(paths.build + "/cache/bc7", ec);
	refresh_settings();
}

// ---------------------------------------------------------------------------------------------------- work
void App::set_dump_mode(int mode)
{
	const int next = mode ? 1 : 0;
	if (next == dump_mode || runner.running())
		return;
	dump_mode = next;
	verified = false;
	dump_modified = accept_modified = false;
	checks.clear();
	if (dump_mode == 1 && prod_keys.empty())
		prod_keys = find_prod_keys(paths, dump);
	for (const char* v : {"dump_mode", "prod_keys", "verified", "dump_modified", "accept_modified", "checks"})
		model.DirtyVariable(v);
	want_focus = true;
	sound(0);
}

void App::browse(int target)
{
	if (target == 0 && dump_mode == 0)
	{
		SDL_ShowOpenFolderDialog(
			[](void* user, const char* const* list, int) {
				App* app = static_cast<App*>(user);
				if (list && list[0])
				{
					std::lock_guard<std::mutex> lock(app->picked_mutex);
					app->picked_folder = list[0];
					app->picked_target = 0;
					app->picked = true;
				}
			},
			this, window, dump.empty() ? nullptr : dump.c_str(), false);
		return;
	}
	static const SDL_DialogFileFilter pkg_filters[] = {
		{"Switch packages (NUP, NSP, XCI)", "nup;nsp;xci"},
		{"All files", "*"},
	};
	static const SDL_DialogFileFilter key_filters[] = {
		{"Switch keys (prod.keys)", "keys"},
		{"All files", "*"},
	};
	if (target == 0)
	{
		SDL_ShowOpenFileDialog(
			[](void* user, const char* const* list, int) {
				App* app = static_cast<App*>(user);
				if (list && list[0])
				{
					std::lock_guard<std::mutex> lock(app->picked_mutex);
					app->picked_folder = list[0];
					app->picked_target = 0;
					app->picked = true;
				}
			},
			this, window, pkg_filters, 2, dump.empty() ? nullptr : dump.c_str(), false);
	}
	else if (target == 1)
	{
		const char* def = !update_pkg.empty() ? update_pkg.c_str() : dump.empty() ? nullptr : dump.c_str();
		SDL_ShowOpenFileDialog(
			[](void* user, const char* const* list, int) {
				App* app = static_cast<App*>(user);
				if (list && list[0])
				{
					std::lock_guard<std::mutex> lock(app->picked_mutex);
					app->picked_folder = list[0];
					app->picked_target = 1;
					app->picked = true;
				}
			},
			this, window, pkg_filters, 2, def, false);
	}
	else
	{
		const char* def = !prod_keys.empty() ? prod_keys.c_str() : dump.empty() ? nullptr : dump.c_str();
		SDL_ShowOpenFileDialog(
			[](void* user, const char* const* list, int) {
				App* app = static_cast<App*>(user);
				if (list && list[0])
				{
					std::lock_guard<std::mutex> lock(app->picked_mutex);
					app->picked_folder = list[0];
					app->picked_target = 2;
					app->picked = true;
				}
			},
			this, window, key_filters, 2, def, false);
	}
}

void App::check_dump()
{
	if (runner.running() || dump.empty())
	{
		if (dump.empty())
		{
			checks = {{dump_mode == 1 ? "Choose your .nup, or your base NSP or XCI file, first" : "Choose the folder of your dump first", "", "fail"}};
			model.DirtyVariable("checks");
		}
		return;
	}
	verified = false;
	checks = {{"Starting the checks", "", "run"}};
	std::vector<std::string> args = {"--dump", dump, "--only", "verify"};
	if (dump_mode == 1)
	{
		args.push_back("--update");
		args.push_back(update_pkg);
		if (!prod_keys.empty())
		{
			args.push_back("--keys");
			args.push_back(prod_keys);
		}
	}
	else
	{
		args.push_back("--update");
		args.push_back("");
	}
	if (accept_modified)
		args.push_back("--accept-modified");
	if (runner.start(paths.repo, args))
	{
		job = Job::verify;
		checking = true;
	}
	else
		checks = {{start_error(paths.repo), "", "fail"}};
	for (const char* v : {"checks", "checking", "verified"})
		model.DirtyVariable(v);
}

void App::start_build()
{
	if (runner.running())
		return;
	std::vector<std::string> args;
	if (!dump.empty())
	{
		args = {"--dump", dump};
		if (dump_mode == 1)
		{
			args.push_back("--update");
			args.push_back(update_pkg);
			if (!prod_keys.empty())
			{
				args.push_back("--keys");
				args.push_back(prod_keys);
			}
		}
		else
		{
			args.push_back("--update");
			args.push_back("");
			if (move_dump)
				args.push_back("--move-dump");
		}
	}
	if (accept_modified)
		args.push_back("--accept-modified");
	build_error.clear();
	mods_rebuild = false;
	if (runner.start(paths.repo, args))
		job = Job::build;
	else
		build_error = start_error(paths.repo);
	go("build");
}

void App::tick_clock()
{
	std::time_t now = std::time(nullptr);
	std::tm* t = std::localtime(&now);
	if (!t)
		return;
	const float m = t->tm_min * 6 + t->tm_sec * 0.1f, h = (t->tm_hour % 12) * 30 + t->tm_min * 0.5f;
	if (m == minute_deg && h == hour_deg)
		return;
	minute_deg = m;
	hour_deg = h;
	model.DirtyVariable("minute_deg");
	model.DirtyVariable("hour_deg");
}

void App::tick()
{
	tick_clock();
	if (screen == "settings")
	{
		int gen;
		{
			std::lock_guard<std::mutex> l(vendor_fetch().m);
			gen = vendor_fetch().gen;
		}
		if (gen != vendor_seen)
			refresh_settings();
	}
	if (leaving && system->GetElapsedTime() - leave_at >= 0.22)
		go_now(next_screen);
	{
		std::lock_guard<std::mutex> lock(picked_mutex);
		if (picked)
		{
			picked = false;
			if (picked_target == 1)
				update_pkg = picked_folder;
			else if (picked_target == 2)
				prod_keys = picked_folder;
			else
				dump = picked_folder;
			if (dump_mode == 1 && picked_target != 2 && prod_keys.empty())
				prod_keys = find_prod_keys(paths, picked_folder);
			verified = false;
			dump_modified = accept_modified = false;    // a new file or folder is checked as it is
			for (const char* v : {"dump", "update_pkg", "prod_keys", "verified", "dump_modified", "accept_modified"})
				model.DirtyVariable(v);
		}
	}
	{
		std::string tag, message;
		const update::State us = update::state(tag, message);
		const int seen = int(us == update::State::checking ? update::State::none : us);   // a check that finds nothing keeps the band (play()'s reason)
		if (us == update::State::done)
			running = false;               // run() then starts the new launcher
		else if (seen != update_seen || message != update_message)
		{
			update_seen = seen;
			update_message = message;
			refresh_title();
		}
	}
	if (!runner.poll() && !((job == Job::build || job == Job::textures) && runner.running()))
		return;
	if (job == Job::verify)
	{
		checks.clear();
		bool modified = false;
		bool has_prog1 = false;
		for (const std::string& l : runner.lines)
		{
			std::string t = l.substr(std::min(l.size(), l.find_first_not_of(' ')));
			modified |= t.find("--accept-modified") != std::string::npos || t.rfind("warning:", 0) == 0;
			has_prog1 |= t.find("program 1 (The Old Picture Book prologue): ok") != std::string::npos;
			if (t.find("--accept-modified") != std::string::npos)    // the command-line advice; the switch above is the launcher's way
				t = "The dump differs from the supported version. Turn on \"Use a modified dump\" to build it anyway.";
			if (!t.empty() && t.rfind("setup:", 0) != 0 && t.rfind("Start the game:", 0) != 0)    // wtbuild's closing lines are not checks
				checks.push_back({t, "", "done"});
		}
		if (modified && !dump_modified)
		{
			dump_modified = true;
			model.DirtyVariable("dump_modified");
		}
		// the screen shows one line: what runs now, "Version verified", or why it failed (the log keeps the rest)
		if (runner.running())
			checks = {{phase_of(runner.current.empty() ? "deps" : runner.current), "", "run"}};
		else
		{
			checking = false;
			verified = std::find(runner.done.begin(), runner.done.end(), "verify") != runner.done.end();
			if (verified && prod_keys.empty())
			{
				const SetupState st = SetupState::read(paths.build);
				if (!st.keys.empty())
				{
					prod_keys = st.keys;
					model.DirtyVariable("prod_keys");
				}
			}
			CheckRow why = checks.empty() ? CheckRow{"The dump did not pass the checks", "", "fail"} : checks.back();
			why.state = "fail";
			Rml::String ok_msg = has_prog1 ? "Version verified (Bayonetta 3 + Old Picture Book prologue)" : "Version verified";
			checks = verified ? std::vector<CheckRow>{{ok_msg, "", "done"}} : std::vector<CheckRow>{why};
			job = Job::none;
		}
		for (const char* v : {"checks", "checking", "verified"})
			model.DirtyVariable(v);
		return;
	}
	if ((job == Job::build || job == Job::textures) && !runner.running())
	{
		const bool built_game = job == Job::build;
		job = Job::none;
		if (runner.exit_code && !play_after_stop)    // (Play's own stop of the textures is no error)
		{
			build_error.clear();
			bool after = false;
			for (const std::string& l : runner.lines)       // what the build printed after FAILED
			{
				if (after && build_error.size() < 600)
					build_error += (build_error.empty() ? "" : " ") + l.substr(std::min(l.size(), l.find_first_not_of(' ')));
				after |= l.find("FAILED") != std::string::npos;
			}
			for (const std::string& l : runner.lines)       // else wtbuild's own reason (its die(): "wtbuild: ..."), as the textures fail
				if (const size_t at = l.find("wtbuild: "); build_error.empty() && at != std::string::npos)
					build_error = l.substr(at + 9);
			if (build_error.empty())
				build_error = !built_game ? "The texture conversion was stopped. Settings goes on with it."
					: runner.failed.empty() ? "The build was stopped." : "The " + runner.failed + " step failed; see build/logs.";
		}
		else if (built_game)
			std::ofstream(paths.build + "/" BUILT_VERSION, std::ios::binary) << WT_VERSION;
		else                                         // #158: made, but without the files that do not decode: wtbuild's warning
			for (const std::string& l : runner.lines)
				if (const size_t at = l.find("warning: "); at != std::string::npos)
					build_error = l.substr(at + 9);
		refresh_title();
		if (screen == "build")
			want_focus = true;                   // Stop is gone: the focus to Play, or Build
		if (play_after_stop)
		{
			play_after_stop = false;
			want_play = true;
		}
#ifdef __APPLE__
		const bool gpu_has_astc = true;          // Apple's GPUs read the game's ASTC textures as they are: nothing to convert
#else
		const bool gpu_has_astc = false;         // not known here: the pack is made, and the game uses it where the GPU lacks ASTC
#endif
		if (!gpu_has_astc && built_game && !runner.exit_code && built && ini_get(paths.config + "/graphics.ini", "", "bc7_textures", "on") == "on" && !file_exists(paths.build + "/cache/bc7/complete"))
		{
			std::error_code ec;
			if (double(std::filesystem::space(paths.build, ec).available) + folder_bytes(paths.build + "/cache/bc7") >= TEX_NEED)
				convert_textures();
			else
				build_error = "The game is built. Converted textures need about 19.5 GB free on this drive, so it will decode textures as it plays. Free the space, then use Settings.";
		}
	}
	refresh_build();
}

// also after a start that stopped part way (fail, ~App): each piece only if init got that far
void App::release_window()
{
	if (window)
		SDL_StopTextInput(window);
	ctx = nullptr;
	if (rml_inited)
	{
		Rml::Shutdown();
		rml_inited = false;
	}
	if (render)
	{
		render->Shutdown();
		render.reset();
	}
	if (system)
	{
		Rml::SetSystemInterface(nullptr);
		system.reset();
	}
	if (gpu)
	{
		if (gpu_claimed && window)
			SDL_ReleaseWindowFromGPUDevice(gpu, window);
		gpu_claimed = false;
		SDL_DestroyGPUDevice(gpu);
		gpu = nullptr;
	}
	for (SDL_Gamepad* p : pads)
		SDL_CloseGamepad(p);
	pads.clear();
}

void App::play()
{
	if (runner.running() && job != Job::textures)
	{
		go(job == Job::verify ? "setup" : "build");   // a build or a dump check: where it shows, with its Stop
		return;
	}
	if (runner.running() && !stale)
	{                                            // the textures: optional, and Settings goes on with them; stopped, then tick() plays
		play_after_stop = true;
		runner.stop();
		return;
	}
	std::string tag, message;
	if (play_only && !after_switch && !update_offered && update::state(tag, message) == update::State::available)
	{
		update_offered = true;                   // --play with a newer release out: the title offers it (issue 143)
		return;
	}
	if (stale)
	{
		play_only = false;                       // the launcher stays until the game matches it
		go("build");
		build_error = runner.running() ? "This game was built by an older version. Stop the texture conversion, then press Rebuild."
			: "This game was built by an older version. Press Rebuild to update it.";
		model.DirtyVariable("build_error");
		return;
	}
	GameStart g = prepare_game(paths, program, after_switch);
	if (!g.error.empty() && program)
	{                                            // the picture book's program is missing: the next Play is the game again
		program_switch_drop(paths);
		program = 0;
	}
	if (!g.error.empty())
	{
		play_only = false;                       // nothing to play: the launcher stays, and says why
		go_now("title");                         // (go() would open the title after this, and its refresh_title wipe the reason)
		status_bad = true;
		status_line = g.error;
		for (const char* v : {"status_bad", "status_line"})
			model.DirtyVariable(v);
		return;
	}
	close_sound();
	if (g.in_process)
	{
		release_window();
		close_log();
		run_in_process(g, paths, window, !play_only);    // does not come back
	}
	returned_code = run_child(paths, window, program);
	program = 0, after_switch = false;
	if (returned_code == PROGRAM_SWITCH_EXIT && (program = program_switch_target(paths)) >= 0)
	{                                            // ExecuteProgram: the program it asked for, at once (tick() plays it)
		after_switch = want_play = true;
		return;
	}
	program = 0;
	if (play_only)
		running = false;
	refresh_title();
}

// ---------------------------------------------------------------------------------------------------- --prepare
namespace {
volatile std::sig_atomic_t g_prepare_stop = 0;   // RecompLauncher's Cancel: the build stops, and resumes at the next run
}

// RecompLauncher's setup step (recomplauncher.json, prepare): the Build screen's build with no window. The arguments after
// --prepare go to wtbuild setup as they are; its steps come out as "progress <0..1> <what>" lines, by the screen's weights.
// A finished build is marked as this release's and its textures converted, as start_build() and tick() do
int prepare_main(int argc, char** argv)
{
	const Paths paths = Paths::find(argc, argv);
#ifndef _WIN32
	std::signal(SIGTERM, [](int) { g_prepare_stop = 1; });
	std::signal(SIGINT, [](int) { g_prepare_stop = 1; });
#endif
	BuildRunner runner;
	std::string said;
	double said_at = -1e9;
	// at most a line a second, and one a minute at least: a step silent for an hour counts as stuck
	auto say = [&](float f, std::string what, bool now = false) {
		char l[512];
		std::snprintf(l, sizeof l, "progress %.3f %s", std::clamp(f, 0.f, 1.f), what.c_str());
		const double t = now_seconds();
		if (now || (l != said && t - said_at >= 1) || t - said_at >= 60)
		{
			std::printf("%s\n", l);
			std::fflush(stdout);
			said = l, said_at = t;
		}
	};
	auto follow = [&](const std::function<void()>& show) {
		while (runner.running())
		{
			if (g_prepare_stop)
				runner.stop();
			if (!runner.poll())
				SDL_Delay(200);
			show();
		}
	};
	auto output = [&] {
		for (const std::string& l : runner.lines)
			std::printf("%s\n", l.c_str());
		std::fflush(stdout);
	};
	std::vector<std::string> setup_args;           // all but --data (Paths::find's), which wtbuild does not take
	for (int i = 2; i < argc; i++)
		if (!std::strcmp(argv[i], "--data"))
			i++;
		else if (std::strncmp(argv[i], "--data=", 7))
			setup_args.push_back(argv[i]);
	if (!runner.start(paths.repo, setup_args))
	{
		std::printf("%s\n", start_error(paths.repo));
		return 1;
	}
	say(0, "Starting the build", true);
	follow([&] {
		const int cur = step_index(runner.current);
		if (cur < 0)
			return;
		float f = 0;
		for (const std::string& s : BuildRunner::steps())
			if (step_index(s) < cur)
				f += weight(s);
		std::string what = phase_of(runner.current);
		what[0] = char(std::toupper(static_cast<unsigned char>(what[0])));
		if ((runner.current == "compile" || runner.current == "convert") && runner.to_compile > 0)
		{
			f += weight(runner.current) * float(runner.compiled) / float(runner.to_compile);
			what += " " + std::to_string(runner.compiled) + " of " + std::to_string(runner.to_compile) + " files";
		}
		say(f * .85f, what);
	});
	if (runner.exit_code || g_prepare_stop)
	{
		output();                                // wtbuild's reason, after its FAILED line
		return runner.exit_code ? runner.exit_code : 1;
	}
	const bool runtimes_failed = runner.runtimes_failed;   // (the textures run below clears it)
	std::ofstream(paths.build + "/" BUILT_VERSION, std::ios::binary) << WT_VERSION;
#ifndef __APPLE__                                // Apple's GPUs read the game's ASTC textures as they are
	std::error_code ec;
	if (ini_get(paths.config + "/graphics.ini", "", "bc7_textures", "on") == "on" && !file_exists(paths.build + "/cache/bc7/complete") &&
		double(std::filesystem::space(paths.build, ec).available) + folder_bytes(paths.build + "/cache/bc7") >= TEX_NEED &&
		runner.start(paths.repo, {}, "textures"))
	{
		say(.85f, "Converting textures", true);
		follow([&] {
			const float f = runner.to_compile > 0 ? float(runner.compiled) / float(runner.to_compile) : 0;
			say(.85f + .15f * f, "Converting textures, archive " + std::to_string(runner.compiled) + " of " + std::to_string(runner.to_compile));
		});
		if (g_prepare_stop)
			return 1;
		if (runner.exit_code)                    // optional: the game decodes the rest as it plays, and Settings goes on with them
			output();
	}
#endif
	say(1, runtimes_failed ? "Ready to play, but the upscaler files you ticked did not download (the game runs FSR 3.1). Prepare again to retry." : "Ready to play", true);
	return 0;
}
