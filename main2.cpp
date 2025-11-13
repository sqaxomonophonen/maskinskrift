#define OVERRIDE_GUI_SCALE 1.0
// tries to autodetect GUI scale if not defined (but fails with mixed DPI
// monitors on my end)

#define MAX_CORRELATION_MATCHES_PER_PAGE 1000
// if threshold is set too low it will generate many matches

#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_opengl2.h"

#include <stdio.h>
#include <SDL.h>
#include <SDL_opengl.h>
#ifdef _WIN32
#include <windows.h>        // SetProcessDPIAware()
#endif

#include <stdlib.h>
#include <stdint.h>
#include <assert.h>
#include <locale.h>

#define STB_DS_IMPLEMENTATION
#include "stb_ds.h"

#include "tinydir.h"

#include "bitmap.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

enum stage {
	FRAME0=0,
	MATCH,
	FINALIZE,
};

struct cam {
	float zoom, pan_x, pan_y;
};

static inline float cam_get_zoom_scale(struct cam* cam)
{
	return exp2f(cam->zoom);
}

static struct {
	int current_page_index;
	GLuint canvas_texture;
	size_t imbuf_sz;
	uint8_t* imbuf;
	enum stage current_stage;

	bool has_frame0;
	int frame0_page_index;
	ImVec2 frame0_coord;

	struct bitmap correlation_bitmap;

	struct intmap final;
	struct bitmap final_tmp;
	struct intmap nudge_tmp;
	struct cam final_cam;
} g;

struct baseline {
	float x0,y0,x1,y1;
};

struct page {
	char* image_path;

	bool bitmap_has_been_loaded;
	struct bitmap bitmap;
	struct intmap correlation_image;
	bool has_correlation_image;

	struct cam cam;

	struct baseline* baseline_arr;

	int correlation_threshold;
	ImVec2* correlation_coord_arr;
	bool show_correlation;
};

#define MAX_NUM_PAGES (1<<12)

static struct {
	int num_pages;
	struct page pages[MAX_NUM_PAGES];

	float upscale_factor;
	float frame_width, frame_height; // bitmap frame bbox
	float corr_x0, corr_y0, corr_x1, corr_y1; // correlation bbox, inside frame bbox
} state;

static int page_compar(const void* va, const void* vb)
{
	const struct page* pa = (struct page*) va;
	const struct page* pb = (struct page*) vb;
	const int d0 = strcmp(pa->image_path, pb->image_path);
	if (d0 != 0) return d0;
	return 0;
}

static void reset(void)
{
	g.has_frame0 = false;
	for (int i=0; i<state.num_pages; ++i) {
		struct page* page = &state.pages[i];
		arrsetlen(page->correlation_coord_arr, 0);
		page->has_correlation_image = false;
	}
	bitmap_free(&g.correlation_bitmap);
	g.current_stage = FRAME0;
}

static void set_frame0(int page_index, float x, float y)
{
	reset();
	g.has_frame0 = true;
	g.frame0_page_index = page_index;
	g.frame0_coord = ImVec2(x + state.corr_x0,y + state.corr_y0);
	struct page* page = &state.pages[page_index];
	const int cx0 = (int)(x + state.corr_x0);
	const int cy0 = (int)(y + state.corr_y0);
	const int cx1 = (int)(x + state.corr_x1);
	const int cy1 = (int)(y + state.corr_y1);
	assert(cx1 > cx0);
	assert(cy1 > cy0);
	bitmap_free(&g.correlation_bitmap);
	bitmap_crop(&g.correlation_bitmap, &page->bitmap, cx0, cy0, (cx1-cx0), (cy1-cy0));
}

static const char* state_file_name = "maskinskrift-v2.txt";

static void save_state(void)
{
	FILE* f = fopen(state_file_name, "w");
	assert((f != NULL) && "could not open file for writing");

	fprintf(f, "upscale_factor %.6f\n", state.upscale_factor);
	fprintf(f, "frame %.6f %.6f\n", state.frame_width, state.frame_height);
	fprintf(f, "corr %.6f %.6f %.6f %.6f\n", state.corr_x0, state.corr_y0, state.corr_x1, state.corr_y1);

	for (int i=0; i<state.num_pages; ++i) {
		struct page* page = &state.pages[i];
		for (int j=0; j<arrlen(page->baseline_arr); ++j) {
			struct baseline* b = &page->baseline_arr[j];
			fprintf(f, "baseline %d %.6f %.6f %.6f %.6f\n", i, b->x0, b->y0, b->x1, b->y1);
		}
	}

	fclose(f);
	printf("saved %s\n", state_file_name);
}

#define CURSOR_RESET() { cursor = ftell(f); }
#define CURSOR_ADVANCE_AT_LEAST(N) { const long _tmp = ftell(f); assert(_tmp >= (cursor+(N))); cursor = _tmp; }
//#define CURSOR_ADVANCE_EXACTLY(N)  { const long _tmp = ftell(f); assert(_tmp == (cursor+(N))); cursor = _tmp; }

static void populate_pages(void)
{
	tinydir_dir dir;
	tinydir_open(&dir, ".");;
	for (; dir.has_next; tinydir_next(&dir)) {
		tinydir_file file;
		tinydir_readfile(&dir, &file);
		if (file.is_dir) continue;
		if (0 != strcmp("pbm", file.extension)) continue;
		assert(state.num_pages < MAX_NUM_PAGES);
		struct page* page = &state.pages[state.num_pages++];
		memset(page, 0, sizeof *page);

		page->image_path = strdup(file.name);

		#if 0
		char buf[1<<12];
		strncpy(buf, page->image_path, sizeof(buf)-8);
		buf[sizeof(buf)-1]=0;
		page->txt_path = strdup(strcat(buf, ".v2.txt"));
		#endif

		printf("page [%s]\n", file.name);

	}
	tinydir_close(&dir);

	qsort(state.pages, state.num_pages, sizeof(state.pages[0]), page_compar);
}

static void fresh_state(void)
{
	memset(&state, 0, sizeof state);
}

static void restore_state(void)
{
	FILE* f = fopen(state_file_name, "r");
	if (f == NULL) {
		fresh_state();
		save_state();
		populate_pages();
		return;
	}

	populate_pages();
	long cursor;
	CURSOR_RESET();
	while (!feof(f)) {
		char buf[1<<16];
		assert(fscanf(f, "%s", buf) >= 0);
		CURSOR_ADVANCE_AT_LEAST(2);
		if (0==strcmp("upscale_factor",buf)) {
			assert(fscanf(f, " %f\n", &state.upscale_factor));
			CURSOR_ADVANCE_AT_LEAST(3);
		} else if (0==strcmp("frame",buf)) {
			assert(fscanf(f, " %f %f\n", &state.frame_width, &state.frame_height));
			CURSOR_ADVANCE_AT_LEAST(5);
		} else if (0==strcmp("corr",buf)) {
			assert(fscanf(f, " %f %f %f %f\n", &state.corr_x0, &state.corr_y0, &state.corr_x1, &state.corr_y1));
			CURSOR_ADVANCE_AT_LEAST(9);
		} else if (0==strcmp("baseline",buf)) {
			struct baseline b;
			int page_index=-1;
			assert(fscanf(f, " %d %f %f %f %f\n", &page_index, &b.x0, &b.y0, &b.x1, &b.y1));
			CURSOR_ADVANCE_AT_LEAST(11);
			assert((0 <= page_index) && (page_index < state.num_pages));
			struct page* page = &state.pages[page_index];
			arrput(page->baseline_arr, b);
		} else {
			assert(!"bad format");
		}
	}
	fclose(f);
}

#if 0
static float deg2rad(float deg)
{
	return deg * (6.283185307179586f / 360.0f);
}
#endif

#if 0
static void push_radio_color(float hue, float sat0 = 1.0f)
{
	ImGui::PushStyleColor(ImGuiCol_CheckMark,      (ImVec4)ImColor::HSV(hue, sat0*0.8f, 0.8f, 1.0f));
	ImGui::PushStyleColor(ImGuiCol_FrameBg,        (ImVec4)ImColor::HSV(hue, sat0*0.3f, 0.4f, 0.3f));
	ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, (ImVec4)ImColor::HSV(hue, sat0*0.4f, 0.5f, 0.5f));
	ImGui::PushStyleColor(ImGuiCol_FrameBgActive,  (ImVec4)ImColor::HSV(hue, sat0*0.5f, 0.6f, 0.6f));
}

static void pop_radio_color(void)
{
	ImGui::PopStyleColor(4);
}
#endif

static void set_imbuf_dim(int width, int height)
{
	const size_t req = 4 * width * height;
	if (req > g.imbuf_sz) {
		g.imbuf = (uint8_t*)realloc(g.imbuf, req);
		assert(g.imbuf != NULL);
		g.imbuf_sz = req;
	}
}

static void load_page(void)
{
	assert((0 <= g.current_page_index) && (g.current_page_index < state.num_pages));
	struct page* page = &state.pages[g.current_page_index];

	if (!page->bitmap_has_been_loaded) {
		bitmap_load_from_pbm(&page->bitmap, page->image_path);
		page->bitmap_has_been_loaded = true;
	}

	struct bitmap* b = &page->bitmap;

	const int width = b->width;
	const int height = b->height;

	set_imbuf_dim(width, height);
	uint8_t* pd = g.imbuf;

	if (!page->show_correlation) {
		for (int y=0; y<height; ++y) {
			for (int x=0; x<width; ++x) {
				const int c = bitmap_safe_get_pixel(b, x, y) ? 255 : 0;
				*(pd++)=c;
				*(pd++)=c;
				*(pd++)=c;
				*(pd++)=255;
			}
		}
	} else {
		int* cp = page->correlation_image.data;
		for (int y=0; y<height; ++y) {
			for (int x=0; x<width; ++x) {
				const int v = *(cp++);
				int r = v*4;
				int g = v;
				int b = v/4;
				if (r>255) r=255;
				if (g>255) g=255;
				if (b>255) b=255;
				*(pd++)=r;
				*(pd++)=g;
				*(pd++)=b;
				*(pd++)=255;
			}
		}
	}

	glBindTexture(GL_TEXTURE_2D, g.canvas_texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, b->width, b->height, 0, GL_RGBA, GL_UNSIGNED_BYTE, g.imbuf);
}

static struct page* get_current_page(void)
{
	assert((0 <= g.current_page_index) && (g.current_page_index < state.num_pages));
	return &state.pages[g.current_page_index];
}

static float page_get_zoom_scale(struct page* page)
{
	assert(page != NULL);
	return cam_get_zoom_scale(&page->cam);
}

#if 0
static void map_screen_to_local(struct page* page, float sw, float sh, float sx, float sy, float* out_lx, float* out_ly)
{
	const float scale = page_get_zoom_scale(page);
	float lx = (sx - page->pan_x) * scale;
	float ly = (sy - page->pan_y) * scale;
	if (out_lx) *out_lx = lx;
	if (out_ly) *out_ly = ly;
}
#endif

static void map_screen_to_local(struct cam* cam, float sw, float sh, float sx, float sy, float* out_lx, float* out_ly)
{
	const float scale = cam_get_zoom_scale(cam);
	float lx = (sx - cam->pan_x) * scale;
	float ly = (sy - cam->pan_y) * scale;
	if (out_lx) *out_lx = lx;
	if (out_ly) *out_ly = ly;
}

static void draw_frame(ImDrawList* draw_list, float sx0, float sy0, struct page* page, float lx, float ly, int style)
{
	ImVec2 frame0 = ImVec2(0, 0);
	ImVec2 frame1 = ImVec2(state.frame_width, state.frame_height);
	ImVec2 corr0 = ImVec2(state.corr_x0, state.corr_y0);
	ImVec2 corr1 = ImVec2(state.corr_x1, state.corr_y1);

	const float scale = page_get_zoom_scale(page);
	#define MAP(P) \
		ImVec2( \
			(lx+P.x)/scale + page->cam.pan_x + sx0  , \
			(ly+P.y)/scale + page->cam.pan_y + sy0    \
		)
	draw_list->AddRect(MAP(frame0), MAP(frame1), (ImU32)ImColor(255,255,0,200));
	draw_list->AddRect(MAP(corr0), MAP(corr1), (ImU32)ImColor(255,0,255,200));
	#undef MAP
}

static void draw_frames(ImDrawList* draw_list, float sx0, float sy0, int page_index)
{
	assert((0 <= page_index) && (page_index < state.num_pages));
	struct page* page = &state.pages[page_index];
	if (g.has_frame0 && g.frame0_page_index == page_index) {
		draw_frame(draw_list, sx0, sy0, page, g.frame0_coord.x - state.corr_x0, g.frame0_coord.y - state.corr_y0, 1);
	}

	const int nc = arrlen(page->correlation_coord_arr);
	for (int i=0; i<nc; ++i) {
		ImVec2* v = &page->correlation_coord_arr[i];
		draw_frame(draw_list, sx0, sy0, page, v->x - state.corr_x0, v->y - state.corr_y0, 2);
	}
}

static void page_correlate(struct page* page)
{
	if (page->has_correlation_image) return;
	intmap_free(&page->correlation_image);
	bitmap_correlate_slow(
		&page->correlation_image,
		0, 0, page->bitmap.width, page->bitmap.height,
		&page->bitmap,
		&g.correlation_bitmap);
	page->has_correlation_image = true;
}

static void page_populate_correlation_matches(struct page* page)
{
	struct intmap* m = &page->correlation_image;
	const int w = m->width;
	const int h = m->height;
	const int* p = m->data;
	arrsetlen(page->correlation_coord_arr, 0);
	arrput(page->correlation_coord_arr, g.frame0_coord); // ensure frame0 is always first
	for (int y=0; y<h; ++y) {
		for (int x=0; x<w; ++x) {
			const int v = *(p++);
			if (v > page->correlation_threshold) continue;

			if (arrlen(page->correlation_coord_arr) >= MAX_CORRELATION_MATCHES_PER_PAGE) {
				printf("found more than %d correlation matches; skipping what remains\n", MAX_CORRELATION_MATCHES_PER_PAGE);
				return;
			}

			// try to find the best match in vicinity
			const ImVec2 p = ImVec2(x,y);
			bool do_add = true;
			for (int i=0; i<arrlen(page->correlation_coord_arr); ++i) {
				const ImVec2 p2 = page->correlation_coord_arr[i];
				const float dx = (p.x - p2.x);
				const float dy = (p.y - p2.y);
				const float d2 = (dx*dx) + (dy*dy);
				if (d2 <= 4*4) {
					do_add = false;
					if (v < m->data[(int)p2.x + w*(int)p2.y]) {
						page->correlation_coord_arr[i] = p;
						break;
					}
				}
			}

			if (do_add) arrput(page->correlation_coord_arr, p);
		}
	}
}

static float point_segment_distance(float px, float py, float ax, float ay, float bx, float by)
{
	const float pax = px-ax;
	const float pay = py-ay;
	const float bax = px-bx;
	const float bay = py-by;
	float h = (pax*bax + pay*bay) / (bax*bax + bay*bay);
	if (h < 0.0f) h = 0.0f;
	if (h > 1.0f) h = 1.0f;
	const float tx = pax - h*bax;
	const float ty = pay - h*bay;
	return sqrtf(tx*tx + ty*ty);
}

static void do_the_big_correlation_thing(void)
{
	const int final_width  = (int)ceilf(state.frame_width  * state.upscale_factor);
	const int final_height = (int)ceilf(state.frame_height * state.upscale_factor);

	intmap_free(&g.final);
	intmap_init(&g.final, final_width, final_height);

	bitmap_free(&g.final_tmp);
	bitmap_init(&g.final_tmp, final_width, final_height);

	const int nudge_radius = ceilf(state.upscale_factor * 2.5f);
	const int nudge_size = 2*nudge_radius;
	intmap_free(&g.nudge_tmp);
	intmap_init(&g.nudge_tmp, nudge_size, nudge_size);

	struct baseline default_baseline = {.x0=0,.y0=0,  .x1=1,.y1=0};

	for (int i=0; i<state.num_pages; ++i) {
		struct page* page = &state.pages[i];
		for (int ii=0; ii<arrlen(page->correlation_coord_arr); ++ii) {
			ImVec2 cc = page->correlation_coord_arr[ii];

			struct baseline* closest_baseline = NULL;
			float closest_baseline_distance = -1;
			for (int iii=0; iii<arrlen(page->baseline_arr); ++iii) {
				struct baseline* b = &page->baseline_arr[iii];
				// note/hack: using correlation box coords as point here
				// because they're probably closer to the baseline. shouldn't
				// really be important, otherwise you've got bigger problems
				const float d = point_segment_distance(cc.x, cc.y, b->x0, b->y0, b->x1, b->y1);
				if ((closest_baseline == NULL) || (d < closest_baseline_distance)) {
					closest_baseline = b;
					closest_baseline_distance = d;
				}
			}
			if (closest_baseline == NULL) closest_baseline = &default_baseline;

			struct baseline base = *closest_baseline;
			// swap baseline points if drawn right to left
			if (base.x0 > base.x1) {
				float tmp;
				tmp=base.x0; base.x0=base.x1; base.x1=tmp;
				tmp=base.y0; base.y0=base.y1; base.y1=tmp;
			}
			float b0x = base.x1 - base.x0;
			float b0y = base.y1 - base.y0;
			assert(b0x >= 0);
			{
				const float r = 1.0f / sqrtf(b0x*b0x + b0y*b0y);
				b0x *= r;
				b0y *= r;
			}

			const float x0 = cc.x - state.corr_x0;
			const float y0 = cc.y - state.corr_y0;
			const float step = 1.0f / state.upscale_factor;

			const float xstep_dx = step * b0x;
			const float xstep_dy = step * b0y;
			const float ystep_dx = -xstep_dy;
			const float ystep_dy = xstep_dx;

			for (int y=0; y<final_height; ++y) {
				float rx = x0 + (float)y*ystep_dx;
				float ry = y0 + (float)y*ystep_dy;
				for (int x=0; x<final_width; ++x) {
					bitmap_safe_put_pixel(&g.final_tmp, x, y, bitmap_safe_get_pixel(&page->bitmap, (int)floorf(rx), (int)floorf(ry)));
					rx += xstep_dx;
					ry += xstep_dy;
				}
			}

			int* wp = g.final.data;
			for (int y=0; y<final_height; ++y) {
				for (int x=0; x<final_width; ++x) {
					*(wp++) += bitmap_safe_get_pixel(&g.final_tmp, x, y);
				}
			}
		}
	}

	set_imbuf_dim(final_width, final_height);
	uint8_t* pd = g.imbuf;
	int* rp = g.final.data;
	for (int y=0; y<final_height; ++y) {
		for (int x=0; x<final_width; ++x) {
			const int v = *(rp++);
			int r = v/5;
			int g = v;
			int b = v*5;
			if (r>255) r=255;
			if (g>255) g=255;
			if (b>255) b=255;
			*(pd++)=r;
			*(pd++)=g;
			*(pd++)=b;
			*(pd++)=255;
		}
	}
	glBindTexture(GL_TEXTURE_2D, g.canvas_texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, final_width, final_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, g.imbuf);

}

int main(int, char**)
{
	setlocale(LC_ALL, "");

	// Setup SDL
#ifdef _WIN32
	::SetProcessDPIAware();
#endif
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0)
	{
		printf("Error: %s\n", SDL_GetError());
		return -1;
	}

	// From 2.0.18: Enable native IME.
#ifdef SDL_HINT_IME_SHOW_UI
	SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
#endif

	// Setup window
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
	SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
	SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
	float main_scale = ImGui_ImplSDL2_GetContentScaleForDisplay(0);
	#ifdef OVERRIDE_GUI_SCALE
	main_scale = OVERRIDE_GUI_SCALE;
	#endif
	const SDL_WindowFlags window_flags = (SDL_WindowFlags)(SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
	SDL_Window* window = SDL_CreateWindow("maskinskrift-v2", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, (int)(1280 * main_scale), (int)(720 * main_scale), window_flags);
	if (window == nullptr) {
		printf("Error: SDL_CreateWindow(): %s\n", SDL_GetError());
		return -1;
	}

	SDL_GLContext gl_context = SDL_GL_CreateContext(window);
	SDL_GL_MakeCurrent(window, gl_context);
	SDL_GL_SetSwapInterval(1); // Enable vsync

	glGenTextures(1, &g.canvas_texture);
	glBindTexture(GL_TEXTURE_2D, g.canvas_texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);

	// Setup Dear ImGui context
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	{
		ImGuiIO& io = ImGui::GetIO();
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;     // Enable Keyboard Controls
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;      // Enable Gamepad Controls
	}

	// Setup Dear ImGui style
	ImGui::StyleColorsDark();
	//ImGui::StyleColorsLight();

	// Setup scaling
	ImGuiStyle& style = ImGui::GetStyle();
	style.ScaleAllSizes(main_scale);        // Bake a fixed style scale. (until we have a solution for dynamic style scaling, changing this requires resetting Style + calling this again)
	style.FontScaleDpi = main_scale;        // Set initial font scale. (using io.ConfigDpiScaleFonts=true makes this unnecessary. We leave both here for documentation purpose)

	// Setup Platform/Renderer backends
	ImGui_ImplSDL2_InitForOpenGL(window, gl_context);
	ImGui_ImplOpenGL2_Init();

	restore_state();

	ImVec4 clear_color = ImVec4(0.20f, 0.10f, 0.00f, 1.0f);
	int loaded_page_index = -1;
	bool show_demo_window = false;
	bool is_panning = false;
	bool done = false;
	bool doing_baselines = false;
	bool is_drawing_baseline = false;
	int match_threshold = 1;

	while (!done) {
		SDL_Event event;
		while (SDL_PollEvent(&event)) {
			ImGui_ImplSDL2_ProcessEvent(&event);
			if (event.type == SDL_QUIT)
				done = true;
			if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE && event.window.windowID == SDL_GetWindowID(window))
				done = true;
		}
		if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) {
			SDL_Delay(10);
			continue;
		}

		ImGui_ImplOpenGL2_NewFrame();
		ImGui_ImplSDL2_NewFrame();
		ImGui::NewFrame();

		ImGuiIO& io = ImGui::GetIO();

		if (show_demo_window) ImGui::ShowDemoWindow(&show_demo_window);

		if (loaded_page_index != g.current_page_index) {
			load_page();
			loaded_page_index = g.current_page_index;
		}

		{
			const ImGuiWindowFlags root_window_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground;
			ImGui::SetNextWindowPos(ImVec2(0,0));
			ImGui::SetNextWindowSize(io.DisplaySize);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0,0));
			ImGui::Begin("root", NULL, root_window_flags);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImGuiStyle().WindowPadding);

			if (ImGui::Button("Setup")) {
				ImGui::OpenPopup("setup_popup");
			}

			if (ImGui::BeginPopup("setup_popup")) {
				ImGui::InputFloat("Frame width", &state.frame_width, 0.1f, 1.0f, "%.1f");
				ImGui::InputFloat("Frame height", &state.frame_height, 0.1f, 1.0f, "%.1f");
				ImGui::InputFloat("Correlate X0", &state.corr_x0, 0.1f, 1.0f, "%.1f");
				ImGui::InputFloat("Correlate Y0", &state.corr_y0, 0.1f, 1.0f, "%.1f");
				ImGui::InputFloat("Correlate X1", &state.corr_x1, 0.1f, 1.0f, "%.1f");
				ImGui::InputFloat("Correlate Y1", &state.corr_y1, 0.1f, 1.0f, "%.1f");
				ImGui::InputFloat("Upscale Factor", &state.upscale_factor, 0.1f, 1.0f, "%.1f");
				ImGui::Separator();
				ImGui::Checkbox("ImGui Demo Window", &show_demo_window);
				ImGui::Text("Application average %.3f ms/frame (%.1f FPS)", 1000.0f / io.Framerate, io.Framerate);
				ImGui::EndPopup();
			}

			ImGui::SameLine();

			bool is_page_mode;
			switch (g.current_stage) {
			case FRAME0:
			case MATCH:
				is_page_mode = true;
				break;
			case FINALIZE:
				is_page_mode = false;
				break;
			default: assert(!"unreachable");
			}

			struct page* page = NULL;
			if (is_page_mode) {
				const int old_index = g.current_page_index;
				if (ImGui::Button("<<") || ImGui::IsKeyPressed(ImGuiKey_PageUp)) {
					--g.current_page_index;
				}
				ImGui::SameLine();
				ImGui::Text("%d/%d", (1+g.current_page_index), state.num_pages);
				//ImGui::SetItemTooltip("%s", get_current_page()->image_path);
				ImGui::SameLine();
				if (ImGui::Button(">>") || ImGui::IsKeyPressed(ImGuiKey_PageDown)) {
					++g.current_page_index;
				}
				if (g.current_page_index != old_index) {
					while (g.current_page_index < 0) g.current_page_index += state.num_pages;
					while (g.current_page_index >= state.num_pages) g.current_page_index -= state.num_pages;
					assert((0 <= g.current_page_index) && (g.current_page_index < state.num_pages));
					load_page();
				}
				page = get_current_page();
			}

			if (g.current_stage == MATCH) {
				assert(page != NULL);
				page_correlate(page);
			}

			if (is_page_mode) {
				ImGui::SameLine();
				ImGui::Checkbox("Baselines", &doing_baselines);
			} else {
				doing_baselines = false;
			}

			if (doing_baselines) {
				ImGui::SameLine();
				assert(page != NULL);
				const int n = arrlen(page->baseline_arr);
				ImGui::BeginDisabled(n==0);
				if (ImGui::Button("Delete last")) {
					arrsetlen(page->baseline_arr, (n-1));
				}
				ImGui::EndDisabled();

			} else {

				switch (g.current_stage) {

				case FRAME0: {
					ImGui::BeginDisabled(!g.has_frame0);
					ImGui::SameLine();
					if (ImGui::Button("Accept initial frame and continue")) {
						g.current_stage = MATCH;
					}
					ImGui::EndDisabled();
				}	break;

				case MATCH: {
					ImGui::SameLine();
					ImGui::SetNextItemWidth(300);
					assert(page != NULL);
					if (ImGui::SliderInt("Corr. threshold", &page->correlation_threshold, 0, 150)) {
						page_populate_correlation_matches(page);
					}

					int num=0;
					for (int i=0; i<state.num_pages; ++i) {
						struct page* p = &state.pages[i];
						num += arrlen(p->correlation_coord_arr);
					}
					ImGui::SameLine();
					ImGui::Text("(%d found)", num);

					ImGui::SameLine();
					if (ImGui::Checkbox("Show corr.", &page->show_correlation)) {
						load_page();
					}

					ImGui::SameLine();
					if (ImGui::Button("Accept all matches and continue")) {
						do_the_big_correlation_thing();
						g.current_stage = FINALIZE;
					}

					ImGui::SameLine();
					if (ImGui::Button("Start over")) reset();
				}	break;

				case FINALIZE: {
					ImGui::SameLine();
					if (ImGui::SliderInt("Match threshold", &match_threshold, 1, 200)) {
						// TODO
					}

					ImGui::SameLine();
					if (ImGui::Button("Refine")) {
						assert(!"TODO");//TODO
					}

					ImGui::SameLine();
					if (ImGui::Button("Export")) {
						assert(!"TODO");//TODO
					}

					ImGui::SameLine();
					if (ImGui::Button("Start over")) reset();
				}	break;

				default: assert(!"unreachable");
				}
			}

			const ImVec2 canvas_p0 = ImGui::GetCursorScreenPos();
			const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
			const ImVec2 canvas_p1 = ImVec2(canvas_p0.x+canvas_size.x, canvas_p0.y+canvas_size.y);
			//const float scale = page_get_zoom_scale(page);
			struct cam* cam = NULL;
			float canvas_texture_width, canvas_texture_height;
			switch (g.current_stage) {

			case FRAME0:
			case MATCH: {
				canvas_texture_width = page->bitmap.width;
				canvas_texture_height = page->bitmap.height;
				assert(page != NULL);
				cam = &page->cam;
			}	break;

			case FINALIZE: {
				canvas_texture_width = g.final.width;
				canvas_texture_height = g.final.height;
				cam = &g.final_cam;
			}	break;

			default: assert(!"unreachable");
			}

			assert(cam != NULL);
			const float scale = cam_get_zoom_scale(cam);

			const ImVec2 uv0 = ImVec2(
				(-cam->pan_x / canvas_texture_width)  * scale,
				(-cam->pan_y / canvas_texture_height) * scale);
			const ImVec2 uv1 = ImVec2(
				uv0.x + (scale * (canvas_size.x / canvas_texture_width)),
				uv0.y + (scale * (canvas_size.y / canvas_texture_height)));

			ImGuiIO& io = ImGui::GetIO();
			ImDrawList* draw_list = ImGui::GetWindowDrawList();

			draw_list->PushClipRect(canvas_p0, canvas_p1);
			draw_list->AddImage((ImTextureID)(intptr_t)g.canvas_texture, canvas_p0, canvas_p1, uv0, uv1);

			if (is_page_mode) draw_frames(draw_list, canvas_p0.x, canvas_p0.y, g.current_page_index);

			ImGui::InvisibleButton("##Canvas", canvas_size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
			ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY); // grab mouse wheel

			const bool drag = ImGui::IsItemActive();
			const bool hover = ImGui::IsItemHovered();
			const bool left_click = hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
			const bool right_click = hover && ImGui::IsMouseClicked(ImGuiMouseButton_Right);
			const float wheel = io.MouseWheel;
			const ImVec2 mpos = io.MousePos;
			const ImVec2 lmpos = ImVec2(mpos.x-canvas_p0.x, mpos.y-canvas_p0.y);

			if (right_click) is_panning = true;
			if (drag && is_panning) {
				cam->pan_x += (mpos.x - io.MousePosPrev.x);
				cam->pan_y += (mpos.y - io.MousePosPrev.y);
			} else {
				is_panning = false;
			}
			if (hover && wheel != 0) {
				float plx,ply;
				map_screen_to_local(cam, canvas_size.x, canvas_size.y, lmpos.x, lmpos.y, &plx, &ply);
				cam->zoom -= wheel * 0.07f; // TODO sensitivity
				float lx,ly;
				map_screen_to_local(cam, canvas_size.x, canvas_size.y, lmpos.x, lmpos.y, &lx, &ly);
				const float scale = cam_get_zoom_scale(cam);
				cam->pan_x += (lx-plx)/scale;
				cam->pan_y += (ly-ply)/scale;
			}

			if (doing_baselines) {
				float lx,ly;
				map_screen_to_local(cam, canvas_size.x, canvas_size.y, lmpos.x, lmpos.y, &lx, &ly);
				if (hover && left_click) {
					is_drawing_baseline = true;
					arrput(page->baseline_arr, ((struct baseline) {
						.x0 = lx,
						.y0 = ly,
					}));
				}
				if (is_drawing_baseline) {
					const int n = arrlen(page->baseline_arr);
					if (n == 0) {
						// not likely to happen, but if somehow the "Delete
						// last" button is triggered while dragging
						is_drawing_baseline = false;
					} else {
						struct baseline* b = &page->baseline_arr[n-1];
						b->x1 = lx;
						b->y1 = ly;
					}
					if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
						is_drawing_baseline = false;
					}
				}
			} else {
				switch (g.current_stage) {

				case FRAME0: {
					if (hover) {
						float lx,ly;
						map_screen_to_local(cam, canvas_size.x, canvas_size.y, lmpos.x, lmpos.y, &lx, &ly);
						draw_frame(draw_list, canvas_p0.x, canvas_p0.y, page, lx, ly, 0);
						if (left_click) {
							set_frame0(g.current_page_index, lx, ly);
						}
					}
				}	break;

				case MATCH: {
				}	break;

				case FINALIZE: {
				}	break;

				default: assert(!"unreachable");
				}
			}

			if (is_page_mode) {
				for (int i=0; i<arrlen(page->baseline_arr); ++i) {
					struct baseline* b = &page->baseline_arr[i];
					const float scale = page_get_zoom_scale(page);
					draw_list->AddLine(
						ImVec2(
							b->x0 / scale + page->cam.pan_x + canvas_p0.x,
							b->y0 / scale + page->cam.pan_y + canvas_p0.y
						),
						ImVec2(
							b->x1 / scale + page->cam.pan_x + canvas_p0.x,
							b->y1 / scale + page->cam.pan_y + canvas_p0.y
						),
						(ImU32)ImColor(200,100,255,200),
						2.5f
					);
				}
			}

			draw_list->PopClipRect();

			ImGui::PopStyleVar();
			ImGui::End();
			ImGui::PopStyleVar();
		}

		// Rendering
		ImGui::Render();
		glViewport(0, 0, (int)io.DisplaySize.x, (int)io.DisplaySize.y);
		glClearColor(clear_color.x * clear_color.w, clear_color.y * clear_color.w, clear_color.z * clear_color.w, clear_color.w);
		glClear(GL_COLOR_BUFFER_BIT);
		//glUseProgram(0); // You may want this if using this code in an OpenGL 3+ context where shaders may be bound
		ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
		SDL_GL_SwapWindow(window);
	}

	// Cleanup
	ImGui_ImplOpenGL2_Shutdown();
	ImGui_ImplSDL2_Shutdown();
	ImGui::DestroyContext();

	SDL_GL_DeleteContext(gl_context);
	SDL_DestroyWindow(window);
	SDL_Quit();

	save_state();

	return 0;
}
