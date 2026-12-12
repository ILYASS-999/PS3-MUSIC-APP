#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_mixer.h>
#include <sys/time.h>
#include <curl/curl.h>
#include <json-c/json.h>
#include <net/net.h>
#include <sys/process.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define SCREEN_W 1280
#define SCREEN_H 720
#define MAX_TRACKS 5
#define MAX_RESPONSE (2 * 1024 * 1024)
#define MAX_TRACK_BYTES (150L * 1024L * 1024L)
#define CACHE_DIR "/dev_hdd0/tmp/naghm"
#define FONT_PATH "/dev_hdd0/game/NAGH00001/USRDIR/LiberationSans-Regular.ttf"
#define CA_CERT_PATH "/dev_hdd0/game/NAGH00001/USRDIR/cacert.pem"

SYS_PROCESS_PARAM(1001, 0x100000);

typedef struct {
	char identifier[128];
	char title[160];
	char creator[128];
	char license[160];
} Track;

typedef struct {
	SDL_Window *window;
	SDL_Renderer *renderer;
	TTF_Font *font;
	TTF_Font *large_font;
	Mix_Music *music;
	Track tracks[MAX_TRACKS];
	int track_count;
	int selected;
	int current_track;
	int playing;
	int paused;
	int network_ready;
	int audio_ready;
	int ttf_ready;
	char query[96];
	char status[192];
	int query_changed;
	int search_focus;
	int preset_index;
} App;

typedef struct {
	char *data;
	size_t size;
	size_t capacity;
} Response;

typedef struct {
	char text[160];
	SDL_Color color;
	SDL_Texture *texture;
	int width;
	int height;
} TextEntry;

static TextEntry text_cache[128];
static unsigned int next_text_entry;

static const SDL_Color COLOR_BG = {17, 19, 23, 255};
static const SDL_Color COLOR_PANEL = {27, 30, 35, 255};
static const SDL_Color COLOR_MUTED = {150, 158, 169, 255};
static const SDL_Color COLOR_WHITE = {245, 247, 249, 255};
static const SDL_Color COLOR_GREEN = {42, 213, 122, 255};
static const char *PRESETS[] = {"ambient", "jazz", "classical", "electronic"};

static void draw_app(App *app);

static void set_color(SDL_Renderer *renderer, SDL_Color color)
{
	SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);
}

static void fill_rect(SDL_Renderer *renderer, int x, int y, int w, int h, SDL_Color color)
{
	SDL_Rect rect = {x, y, w, h};
	set_color(renderer, color);
	SDL_RenderFillRect(renderer, &rect);
}

static void draw_text(App *app, const char *text, int x, int y, SDL_Color color, TTF_Font *font)
{
	if (!text || !*text || !font)
		return;

	TextEntry *entry = NULL;
	for (size_t i = 0; i < sizeof(text_cache) / sizeof(text_cache[0]); ++i) {
		if (text_cache[i].texture && text_cache[i].color.r == color.r &&
			text_cache[i].color.g == color.g && text_cache[i].color.b == color.b &&
			strcmp(text_cache[i].text, text) == 0) {
			entry = &text_cache[i];
			break;
		}
	}

	if (!entry) {
		entry = &text_cache[next_text_entry++ % (sizeof(text_cache) / sizeof(text_cache[0]))];
		if (entry->texture)
			SDL_DestroyTexture(entry->texture);
		SDL_Surface *surface = TTF_RenderUTF8_Blended(font, text, color);
		if (!surface)
			return;
		entry->texture = SDL_CreateTextureFromSurface(app->renderer, surface);
		entry->width = surface->w;
		entry->height = surface->h;
		entry->color = color;
		snprintf(entry->text, sizeof(entry->text), "%s", text);
		SDL_FreeSurface(surface);
		if (!entry->texture)
			return;
	}

	SDL_Rect destination = {x, y, entry->width, entry->height};
	SDL_RenderCopy(app->renderer, entry->texture, NULL, &destination);
}

static size_t receive_data(void *data, size_t size, size_t count, void *user_data)
{
	Response *response = (Response *)user_data;
	size_t bytes = size * count;
	if (response->size + bytes > MAX_RESPONSE)
		return 0;
	if (response->size + bytes + 1 > response->capacity) {
		size_t capacity = response->capacity ? response->capacity * 2 : 8192;
		while (capacity < response->size + bytes + 1)
			capacity *= 2;
		char *grown = (char *)realloc(response->data, capacity);
		if (!grown)
			return 0;
		response->data = grown;
		response->capacity = capacity;
	}
	memcpy(response->data + response->size, data, bytes);
	response->size += bytes;
	response->data[response->size] = '\0';
	return bytes;
}

static int http_get(const char *url, Response *response)
{
	CURL *curl = curl_easy_init();
	if (!curl)
		return 0;
	response->data = NULL;
	response->size = 0;
	response->capacity = 0;
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 45L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "Naghm-PS3/1.0");
	curl_easy_setopt(curl, CURLOPT_CAINFO, CA_CERT_PATH);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_data);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, response);
	CURLcode result = curl_easy_perform(curl);
	long status = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	curl_easy_cleanup(curl);
	return result == CURLE_OK && status >= 200 && status < 300;
}

static void sanitize_query(char *query)
{
	size_t out = 0;
	int previous_space = 1;
	for (size_t i = 0; query[i] && out < 70; ++i) {
		unsigned char ch = (unsigned char)query[i];
		if (isalnum(ch)) {
			query[out++] = (char)ch;
			previous_space = 0;
		} else if (ch == ' ' && !previous_space) {
			query[out++] = ' ';
			previous_space = 1;
		}
	}
	if (out && query[out - 1] == ' ')
		--out;
	query[out] = '\0';
}

static const char *json_string(json_object *object, const char *key)
{
	json_object *value = NULL;
	if (!json_object_object_get_ex(object, key, &value) || !json_object_is_type(value, json_type_string))
		return "";
	return json_object_get_string(value);
}

static int valid_identifier(const char *identifier)
{
	if (!identifier[0] || strstr(identifier, ".."))
		return 0;
	for (const unsigned char *p = (const unsigned char *)identifier; *p; ++p)
		if (!isalnum(*p) && *p != '-' && *p != '_')
			return 0;
	return 1;
}

static void load_tracks(App *app)
{
	sanitize_query(app->query);
	if (!app->query[0])
		snprintf(app->query, sizeof(app->query), "ambient");

	if (!app->network_ready) {
		snprintf(app->status, sizeof(app->status), "Network is not available. Check the PS3 connection.");
		return;
	}

	snprintf(app->status, sizeof(app->status), "Searching Internet Archive...");
	draw_app(app);
	CURL *curl = curl_easy_init();
	if (!curl) {
		snprintf(app->status, sizeof(app->status), "Could not initialize the network search.");
		return;
	}
	char search_query[320];
	snprintf(search_query, sizeof(search_query),
		"collection:opensource_audio AND mediatype:audio AND (title:(%s) OR creator:(%s))",
		app->query, app->query);
	char *encoded = curl_easy_escape(curl, search_query, 0);
	if (!encoded) {
		curl_easy_cleanup(curl);
		snprintf(app->status, sizeof(app->status), "Could not prepare the search.");
		return;
	}
	char url[1024];
	snprintf(url, sizeof(url),
		"https://archive.org/advancedsearch.php?q=%s&fl%%5B%%5D=identifier&fl%%5B%%5D=title&fl%%5B%%5D=creator&fl%%5B%%5D=licenseurl&rows=%d&page=1&output=json",
		encoded, MAX_TRACKS);
	curl_free(encoded);
	curl_easy_cleanup(curl);

	Response response = {0};
	if (!http_get(url, &response)) {
		free(response.data);
		snprintf(app->status, sizeof(app->status), "Search failed. Check your connection and try again.");
		return;
	}

	json_object *root = json_tokener_parse(response.data);
	free(response.data);
	if (!root) {
		snprintf(app->status, sizeof(app->status), "The music catalog returned unreadable data.");
		return;
	}
	json_object *outer = NULL;
	json_object *docs = NULL;
	if (!json_object_object_get_ex(root, "response", &outer) ||
		!json_object_object_get_ex(outer, "docs", &docs) ||
		!json_object_is_type(docs, json_type_array)) {
		json_object_put(root);
		snprintf(app->status, sizeof(app->status), "No results were returned.");
		return;
	}

	app->track_count = 0;
	for (size_t i = 0; i < json_object_array_length(docs) && app->track_count < MAX_TRACKS; ++i) {
		json_object *item = json_object_array_get_idx(docs, i);
		Track *track = &app->tracks[app->track_count];
		const char *identifier = json_string(item, "identifier");
		const char *title = json_string(item, "title");
		const char *creator = json_string(item, "creator");
		const char *license = json_string(item, "licenseurl");
		if (!valid_identifier(identifier) || !title[0])
			continue;
		snprintf(track->identifier, sizeof(track->identifier), "%s", identifier);
		snprintf(track->title, sizeof(track->title), "%s", title);
		snprintf(track->creator, sizeof(track->creator), "%s", creator[0] ? creator : "Unknown artist");
		snprintf(track->license, sizeof(track->license), "%s", license);
		++app->track_count;
	}
	json_object_put(root);
	app->selected = 0;
	if (app->track_count)
		snprintf(app->status, sizeof(app->status), "%d catalog results. Select a track to play.", app->track_count);
	else
		snprintf(app->status, sizeof(app->status), "No results. Try another search term.");
}

static size_t write_file(void *data, size_t size, size_t count, void *user_data)
{
	FILE *file = (FILE *)user_data;
	return fwrite(data, size, count, file);
}

static int too_large(void *user_data, curl_off_t download_total, curl_off_t downloaded,
	curl_off_t upload_total, curl_off_t uploaded)
{
	(void)user_data;
	(void)download_total;
	(void)upload_total;
	(void)uploaded;
	return downloaded > MAX_TRACK_BYTES;
}

static int find_mp3_url(const char *identifier, char *url, size_t url_size)
{
	char metadata_url[320];
	snprintf(metadata_url, sizeof(metadata_url), "https://archive.org/metadata/%s", identifier);
	Response response = {0};
	if (!http_get(metadata_url, &response)) {
		free(response.data);
		return 0;
	}
	json_object *root = json_tokener_parse(response.data);
	free(response.data);
	if (!root)
		return 0;

	json_object *files = NULL;
	int found = 0;
	if (json_object_object_get_ex(root, "files", &files) && json_object_is_type(files, json_type_array)) {
		for (size_t i = 0; i < json_object_array_length(files); ++i) {
			json_object *file = json_object_array_get_idx(files, i);
			const char *name = json_string(file, "name");
			const char *format = json_string(file, "format");
			size_t name_length = strlen(name);
			if (name_length < 4 || strcasecmp(name + name_length - 4, ".mp3") != 0)
				continue;
			if (format[0] && strstr(format, "MP3") == NULL)
				continue;
			CURL *curl = curl_easy_init();
			if (!curl)
				break;
			char *encoded_name = curl_easy_escape(curl, name, 0);
			if (encoded_name) {
				snprintf(url, url_size, "https://archive.org/download/%s/%s", identifier, encoded_name);
				curl_free(encoded_name);
				found = 1;
			}
			curl_easy_cleanup(curl);
			if (found)
				break;
		}
	}
	json_object_put(root);
	return found;
}

static void play_track(App *app, int index)
{
	if (index < 0 || index >= app->track_count)
		return;
	Track *track = &app->tracks[index];
	snprintf(app->status, sizeof(app->status), "Finding an MP3 stream for %s...", track->title);
	draw_app(app);
	char url[1024];
	if (!find_mp3_url(track->identifier, url, sizeof(url))) {
		snprintf(app->status, sizeof(app->status), "No MP3 file is available for this item.");
		return;
	}

	mkdir(CACHE_DIR, 0777);
	char path[256];
	snprintf(path, sizeof(path), CACHE_DIR "/%s.mp3", track->identifier);
	FILE *file = fopen(path, "wb");
	if (!file) {
		snprintf(app->status, sizeof(app->status), "Cannot create a music cache file on the PS3 HDD.");
		return;
	}
	snprintf(app->status, sizeof(app->status), "Downloading a playable copy...");
	draw_app(app);
	CURL *curl = curl_easy_init();
	if (!curl) {
		fclose(file);
		remove(path);
		snprintf(app->status, sizeof(app->status), "Could not start the audio download.");
		return;
	}
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "Naghm-PS3/1.0");
	curl_easy_setopt(curl, CURLOPT_CAINFO, CA_CERT_PATH);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_file);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);
	curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, too_large);
	CURLcode result = curl_easy_perform(curl);
	long status = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	curl_easy_cleanup(curl);
	fclose(file);
	if (result != CURLE_OK || status < 200 || status >= 300) {
		remove(path);
		snprintf(app->status, sizeof(app->status), "Download failed: %s", result == CURLE_ABORTED_BY_CALLBACK ?
			"file is larger than 150 MB" : "check the network and try again");
		return;
	}

	Mix_Music *music = Mix_LoadMUS(path);
	if (!music) {
		remove(path);
		snprintf(app->status, sizeof(app->status), "This MP3 could not be decoded by the PS3 audio library.");
		return;
	}
	if (app->music) {
		Mix_HaltMusic();
		Mix_FreeMusic(app->music);
	}
	app->music = music;
	app->selected = index;
	app->playing = Mix_PlayMusic(app->music, 1) == 0;
	app->current_track = app->playing ? index : -1;
	app->paused = 0;
	if (app->playing)
		snprintf(app->status, sizeof(app->status), "Playing from Internet Archive. Source and license belong to the item.");
	else
		snprintf(app->status, sizeof(app->status), "Playback failed: %s", Mix_GetError());
}

static void draw_cover(App *app, int x, int y, int size, int variant)
{
	static const SDL_Color covers[] = {
		{39, 101, 82, 255}, {103, 65, 138, 255}, {161, 82, 55, 255},
		{55, 99, 150, 255}, {164, 125, 43, 255}
	};
	SDL_Color cover = covers[variant % (sizeof(covers) / sizeof(covers[0]))];
	fill_rect(app->renderer, x, y, size, size, cover);
	fill_rect(app->renderer, x + size / 5, y + size / 5, size * 3 / 5, size * 3 / 5, COLOR_BG);
	fill_rect(app->renderer, x + size * 2 / 5, y + size * 2 / 5, size / 5, size / 5, COLOR_GREEN);
	fill_rect(app->renderer, x + size / 5, y + size * 3 / 5, size / 5, size / 5, COLOR_WHITE);
	fill_rect(app->renderer, x + size * 3 / 5, y + size / 5, size / 5, size / 5, COLOR_WHITE);
}

static void draw_player_button(App *app, int x, int y)
{
	SDL_Rect button = {x, y, 42, 42};
	set_color(app->renderer, COLOR_GREEN);
	SDL_RenderFillRect(app->renderer, &button);
	if (app->paused || !app->playing) {
		SDL_Point points[] = {{x + 16, y + 11}, {x + 16, y + 31}, {x + 31, y + 21}};
		set_color(app->renderer, COLOR_BG);
		SDL_RenderDrawLines(app->renderer, points, 3);
		SDL_RenderDrawLine(app->renderer, x + 16, y + 11, x + 16, y + 31);
		SDL_RenderDrawLine(app->renderer, x + 16, y + 31, x + 31, y + 21);
		SDL_RenderDrawLine(app->renderer, x + 31, y + 21, x + 16, y + 11);
	} else {
		fill_rect(app->renderer, x + 14, y + 12, 5, 18, COLOR_BG);
		fill_rect(app->renderer, x + 24, y + 12, 5, 18, COLOR_BG);
	}
}

static void draw_app(App *app)
{
	SDL_SetRenderDrawColor(app->renderer, COLOR_BG.r, COLOR_BG.g, COLOR_BG.b, COLOR_BG.a);
	SDL_RenderClear(app->renderer);

	fill_rect(app->renderer, 0, 0, 224, SCREEN_H, (SDL_Color){13, 15, 18, 255});
	draw_text(app, "NAGHM", 32, 32, COLOR_GREEN, app->large_font);
	draw_text(app, "MUSIC, YOUR WAY", 33, 75, COLOR_MUTED, app->font);
	fill_rect(app->renderer, 32, 112, 160, 1, (SDL_Color){54, 59, 66, 255});
	draw_text(app, "DISCOVER", 32, 143, COLOR_WHITE, app->font);
	draw_text(app, "OPEN MUSIC CATALOG", 32, 175, COLOR_MUTED, app->font);
	draw_text(app, "AMBIENT", 32, 227, strcmp(app->query, "ambient") == 0 ? COLOR_GREEN : COLOR_MUTED, app->font);
	draw_text(app, "JAZZ", 32, 264, strcmp(app->query, "jazz") == 0 ? COLOR_GREEN : COLOR_MUTED, app->font);
	draw_text(app, "CLASSICAL", 32, 301, strcmp(app->query, "classical") == 0 ? COLOR_GREEN : COLOR_MUTED, app->font);
	draw_text(app, "ELECTRONIC", 32, 338, strcmp(app->query, "electronic") == 0 ? COLOR_GREEN : COLOR_MUTED, app->font);
	draw_text(app, "SEARCH + ENTER", 32, 397, COLOR_MUTED, app->font);
	draw_text(app, "D-PAD  MOVE", 32, 584, COLOR_MUTED, app->font);
	draw_text(app, "X / ENTER  PLAY", 32, 610, COLOR_MUTED, app->font);

	draw_text(app, "GOOD EVENING", 260, 28, COLOR_MUTED, app->font);
	fill_rect(app->renderer, 823, 28, 414, 46, COLOR_PANEL);
	SDL_Rect search_border = {823, 28, 414, 46};
	set_color(app->renderer, (SDL_Color){66, 72, 81, 255});
	SDL_RenderDrawRect(app->renderer, &search_border);
	char search_label[128];
	snprintf(search_label, sizeof(search_label), "SEARCH: %s", app->query);
	draw_text(app, search_label, 842, 42, COLOR_WHITE, app->font);

	fill_rect(app->renderer, 260, 94, 977, 226, (SDL_Color){32, 62, 54, 255});
	fill_rect(app->renderer, 260, 94, 977, 226, (SDL_Color){26, 47, 42, 255});
	draw_text(app, "A WORLD OF MUSIC", 296, 125, COLOR_GREEN, app->font);
	draw_text(app, "Find your next", 296, 165, COLOR_WHITE, app->large_font);
	draw_text(app, "favorite sound.", 296, 202, COLOR_WHITE, app->large_font);
	draw_text(app, "Independent recordings from the Internet Archive.", 296, 259, (SDL_Color){193, 205, 198, 255}, app->font);
	draw_cover(app, 1012, 119, 158, 2);
	fill_rect(app->renderer, 1170, 119, 25, 158, COLOR_GREEN);
	fill_rect(app->renderer, 1195, 149, 20, 128, (SDL_Color){242, 182, 91, 255});
	fill_rect(app->renderer, 1206, 179, 9, 98, COLOR_WHITE);

	draw_text(app, "POPULAR RIGHT NOW", 260, 351, COLOR_WHITE, app->large_font);
	draw_text(app, app->status, 260, 386, COLOR_MUTED, app->font);

	for (int i = 0; i < app->track_count && i < 5; ++i) {
		int y = 425 + i * 40;
		if (i == app->selected)
			fill_rect(app->renderer, 250, y - 5, 987, 38, (SDL_Color){35, 40, 46, 255});
		draw_cover(app, 260, y, 30, i);
		draw_text(app, app->tracks[i].title, 304, y + 1,
			i == app->selected ? COLOR_GREEN : COLOR_WHITE, app->font);
		draw_text(app, app->tracks[i].creator, 690, y + 2, COLOR_MUTED, app->font);
		char track_no[12];
		snprintf(track_no, sizeof(track_no), "%02d", i + 1);
		draw_text(app, track_no, 1210, y + 2, COLOR_MUTED, app->font);
	}

	fill_rect(app->renderer, 0, 640, SCREEN_W, 80, (SDL_Color){24, 27, 31, 255});
	fill_rect(app->renderer, 0, 640, SCREEN_W, 1, (SDL_Color){52, 57, 64, 255});
	if (app->current_track >= 0 && app->current_track < app->track_count) {
		draw_cover(app, 24, 651, 56, app->current_track);
		draw_text(app, app->tracks[app->current_track].title, 94, 654, COLOR_WHITE, app->font);
		draw_text(app, app->tracks[app->current_track].creator, 94, 678, COLOR_MUTED, app->font);
	} else {
		draw_text(app, "CHOOSE A TRACK TO START LISTENING", 28, 668, COLOR_MUTED, app->font);
	}
	draw_player_button(app, 619, 657);
	draw_text(app, "SOURCE: INTERNET ARCHIVE", 1005, 669, COLOR_MUTED, app->font);
	SDL_RenderPresent(app->renderer);
}

static void pause_playback(App *app)
{
	if (!app->music)
		return;
	if (Mix_PlayingMusic() && !Mix_PausedMusic()) {
		Mix_PauseMusic();
		app->paused = 1;
	} else if (Mix_PausedMusic()) {
		Mix_ResumeMusic();
		app->paused = 0;
		app->playing = 1;
	} else if (app->music && Mix_PlayMusic(app->music, 1) == 0) {
		app->paused = 0;
		app->playing = 1;
	}
}

static void search_preset(App *app, const char *query)
{
	snprintf(app->query, sizeof(app->query), "%s", query);
	app->query_changed = 0;
	app->search_focus = 0;
	for (int i = 0; i < (int)(sizeof(PRESETS) / sizeof(PRESETS[0])); ++i)
		if (strcmp(PRESETS[i], query) == 0)
			app->preset_index = i;
	load_tracks(app);
}

int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	App app;
	memset(&app, 0, sizeof(app));
	app.current_track = -1;
	snprintf(app.query, sizeof(app.query), "ambient");
	snprintf(app.status, sizeof(app.status), "Connecting to the open music catalog...");

	if (SDL_Init(SDL_INIT_VIDEO) != 0)
		return 1;
	app.ttf_ready = TTF_Init() == 0;
	app.window = SDL_CreateWindow("Naghm", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
		SCREEN_W, SCREEN_H, 0);
	if (!app.window) {
		if (app.ttf_ready)
			TTF_Quit();
		SDL_Quit();
		return 1;
	}
	app.renderer = SDL_CreateRenderer(app.window, -1, SDL_RENDERER_ACCELERATED);
	if (!app.renderer)
		app.renderer = SDL_CreateRenderer(app.window, -1, SDL_RENDERER_SOFTWARE);
	if (!app.renderer) {
		SDL_DestroyWindow(app.window);
		if (app.ttf_ready)
			TTF_Quit();
		SDL_Quit();
		return 1;
	}
	SDL_RenderSetLogicalSize(app.renderer, SCREEN_W, SCREEN_H);
	if (app.ttf_ready) {
		app.font = TTF_OpenFont(FONT_PATH, 18);
		app.large_font = TTF_OpenFont(FONT_PATH, 30);
	}
	if (!app.ttf_ready || !app.font || !app.large_font)
		snprintf(app.status, sizeof(app.status), "Could not load the bundled interface font.");
	SDL_SetRenderDrawBlendMode(app.renderer, SDL_BLENDMODE_BLEND);
	draw_app(&app);

	if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
		Mix_Init(MIX_INIT_MP3);
		app.audio_ready = Mix_OpenAudio(44100, AUDIO_S16SYS, 2, 2048) == 0;
	}
	if (!app.audio_ready)
		snprintf(app.status, sizeof(app.status), "Audio is unavailable; browsing is still enabled.");
	if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0)
		snprintf(app.status, sizeof(app.status), "Controller input is unavailable; use keyboard or mouse.");

	app.network_ready = netInitialize() == 0;
	if (app.network_ready) {
		curl_global_init(CURL_GLOBAL_DEFAULT);
		load_tracks(&app);
	} else {
		snprintf(app.status, sizeof(app.status), "Connect the PS3 to the Internet, then relaunch Naghm.");
	}

	int running = 1;
	SDL_StartTextInput();
	SDL_GameController *controller = NULL;
	if (SDL_NumJoysticks() > 0 && SDL_IsGameController(0))
		controller = SDL_GameControllerOpen(0);
	while (running) {
		SDL_Event event;
		while (SDL_PollEvent(&event)) {
			if (event.type == SDL_QUIT)
				running = 0;
			else if (event.type == SDL_TEXTINPUT) {
				if (app.search_focus) {
					if (!app.query_changed)
						app.query[0] = '\0';
					size_t current = strlen(app.query);
					size_t incoming = strlen(event.text.text);
					if (current + incoming < sizeof(app.query) - 1) {
						strcat(app.query, event.text.text);
						app.query_changed = 1;
					}
				}
			} else if (event.type == SDL_MOUSEBUTTONDOWN) {
				int x = event.button.x;
				int y = event.button.y;
				if (x >= 823 && x <= 1237 && y >= 28 && y <= 74) {
					app.search_focus = 1;
					app.query_changed = 0;
				} else if (x < 224 && y >= 215 && y < 363) {
					int preset = (y - 215) / 37;
					if (preset >= 0 && preset < 4)
						search_preset(&app, PRESETS[preset]);
				} else if (x >= 250 && y >= 420 && y < 620) {
					int index = (y - 420) / 40;
					if (index < app.track_count) {
						app.selected = index;
						play_track(&app, index);
					}
				} else if (x >= 619 && x <= 661 && y >= 657 && y <= 699) {
					pause_playback(&app);
				}
			} else if (event.type == SDL_KEYDOWN) {
				switch (event.key.keysym.sym) {
				case SDLK_ESCAPE:
					running = 0;
					break;
				case SDLK_SLASH:
					app.search_focus = 1;
					app.query_changed = 0;
					break;
				case SDLK_BACKSPACE: {
					size_t len = strlen(app.query);
					if (app.search_focus && len) {
						app.query[len - 1] = '\0';
						app.query_changed = 1;
					}
					break;
				}
				case SDLK_RETURN:
				case SDLK_KP_ENTER:
					if (app.search_focus || app.query_changed || !app.track_count) {
						load_tracks(&app);
						app.query_changed = 0;
						app.search_focus = 0;
					} else if (app.track_count) {
						play_track(&app, app.selected);
					}
					break;
				case SDLK_UP:
					if (app.track_count)
						app.selected = (app.selected + app.track_count - 1) % app.track_count;
					break;
				case SDLK_DOWN:
					if (app.track_count)
						app.selected = (app.selected + 1) % app.track_count;
					break;
				case SDLK_SPACE:
					pause_playback(&app);
					break;
				case SDLK_1:
					search_preset(&app, "ambient");
					break;
				case SDLK_2:
					search_preset(&app, "jazz");
					break;
				case SDLK_3:
					search_preset(&app, "classical");
					break;
				case SDLK_4:
					search_preset(&app, "electronic");
					break;
				default:
					break;
				}
			} else if (event.type == SDL_CONTROLLERBUTTONDOWN) {
				switch (event.cbutton.button) {
				case SDL_CONTROLLER_BUTTON_DPAD_UP:
					if (app.track_count)
						app.selected = (app.selected + app.track_count - 1) % app.track_count;
					break;
				case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
					if (app.track_count)
						app.selected = (app.selected + 1) % app.track_count;
					break;
				case SDL_CONTROLLER_BUTTON_A:
					if (app.track_count)
						play_track(&app, app.selected);
					break;
				case SDL_CONTROLLER_BUTTON_X:
					pause_playback(&app);
					break;
				case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
					app.preset_index = (app.preset_index + 3) % 4;
					search_preset(&app, PRESETS[app.preset_index]);
					break;
				case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
					app.preset_index = (app.preset_index + 1) % 4;
					search_preset(&app, PRESETS[app.preset_index]);
					break;
				case SDL_CONTROLLER_BUTTON_B:
					running = 0;
					break;
				default:
					break;
				}
			}
		}
		if (app.playing && !Mix_PlayingMusic() && !Mix_PausedMusic())
			app.playing = 0;
		draw_app(&app);
		SDL_Delay(16);
	}
	SDL_StopTextInput();
	if (controller)
		SDL_GameControllerClose(controller);
	if (app.music) {
		Mix_HaltMusic();
		Mix_FreeMusic(app.music);
	}
	if (app.audio_ready) {
		Mix_CloseAudio();
		Mix_Quit();
	}
	if (app.network_ready) {
		curl_global_cleanup();
		netDeinitialize();
	}

	for (size_t i = 0; i < sizeof(text_cache) / sizeof(text_cache[0]); ++i)
		if (text_cache[i].texture)
			SDL_DestroyTexture(text_cache[i].texture);
	if (app.font)
		TTF_CloseFont(app.font);
	if (app.large_font)
		TTF_CloseFont(app.large_font);
	SDL_DestroyRenderer(app.renderer);
	SDL_DestroyWindow(app.window);
	if (app.ttf_ready)
		TTF_Quit();
	SDL_Quit();
	return 0;
}
