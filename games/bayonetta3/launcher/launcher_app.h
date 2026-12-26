// Witch Time's own part of the launcher (affogato/launcher/src/app.cpp, GameApp): the dial's clock, the settings' staircase,
// the title's logo, which breaks once at the start, and the choice of icon
struct GameApp {
	static void bind(App& a, Rml::DataModelConstructor& c)
	{
		intro = a.returned_code < 0 && !a.play_only;    // not after a game or with --play
		c.Bind("intro", &intro);
		c.Bind("hour_deg", &hour_deg);
		c.Bind("minute_deg", &minute_deg);
		c.Bind("row_step", &row_step);
		c.Bind("row_pitch", &row_pitch);
		c.Bind("tight", &tight);
		c.Bind("row_note", &row_note);
	}

	static void refresh(App& a)
	{
		use_icon(a);
		// the staircase: every row steps right by the diagonal's own slope (22 degrees), so the slivers at the
		// rows' left ends join into one line beside the rule. Tabs past 11 rows tighten their pitch so the last row clears the band,
		// and where a row has no height for its note, the band has the chosen row's.
		const int total_rows = int(a.settings.size()) + (a.tab == 1 || a.tab == 4 || (a.tab == 2 && a.vendor_row) ? 1 : 0);
		row_pitch = total_rows > 11 ? 556.f / float(total_rows) : 50.f;
		row_step = row_pitch * 0.4040f;
		tight = total_rows > 11;
		a.model.DirtyVariable("row_step");
		a.model.DirtyVariable("row_pitch");
		a.model.DirtyVariable("tight");
	}

	static const SDL_DialogFileFilter* filters(const std::string&) { return nullptr; }
	static bool picked(App&, const std::string&, const std::string&) { return false; }

	static bool tick(App& a)
	{
		if (intro && a.screen != "title")
			intro = false, a.model.DirtyVariable("intro");
		Rml::Element* f = tight && a.screen == "settings" ? a.ctx->GetFocusElement() : nullptr;
		Rml::String note;
		for (const auto& s : a.settings)
			if (f && f->GetAttribute<int>("index", -1) == s.index)
				note = s.note;
		if (note != row_note)
			row_note = note, a.model.DirtyVariable("row_note");
		const std::time_t now = std::time(nullptr);
		const std::tm* t = std::localtime(&now);
		if (!t)
			return false;
		const float m = t->tm_min * 6 + t->tm_sec * 0.1f, h = (t->tm_hour % 12) * 30 + t->tm_min * 0.5f;
		if (m == minute_deg && h == hour_deg)
			return false;
		minute_deg = m;
		hour_deg = h;
		a.model.DirtyVariable("minute_deg");
		a.model.DirtyVariable("hour_deg");
		return false;                            // the screen is drawn at the loop's own next turn
	}

private:
	static inline bool intro = false, tight = false;
	static inline Rml::String row_note;
	static inline float hour_deg = 0, minute_deg = 0;    // at this machine's local time
	static inline float row_step = 26, row_pitch = 50;   // dp each settings row steps right of, and down from, the one above
	static inline std::string shown;

	static void use_icon(App& a)
	{
		const bool ornate = ini_get(a.paths.config + "/launcher.ini", "", "icon", "standard") == "ornate";
		a.icon_file = a.paths.ui + (ornate ? "/img/icon-ornate.png" : "/img/icon.png");
		if (a.icon_file == shown)
			return;
		const bool first = shown.empty();
		shown = a.icon_file;
#ifdef _WIN32
		if (first && !ornate)                    // the standard one: the program's own, which has a drawing for each size
			return;
#else
		(void)first;
#endif
#if SDL_VERSION_ATLEAST(3, 4, 0)
		if (SDL_Surface* icon = SDL_LoadPNG(a.icon_file.c_str()))
		{
			SDL_SetWindowIcon(a.window, icon);
			SDL_DestroySurface(icon);
		}
#endif
	}
};
