#define OVERRIDE_GUI_SCALE 1.0
// tries to autodetect GUI scale if not defined (but fails with mixed DPI
// monitors on my end)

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

#include "tinydir.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

static uint8_t* bytes_buf;
static size_t bytes_bufsz;
static uint8_t* image_buf;
static size_t image_bufsz;

static int operation_index;

static void load_texture_from_pbm(const char* filename, uint8_t** out_image, GLuint* out_texture, int* out_width, int* out_height)
{
	FILE* f = fopen(filename, "rb");
	assert((f != NULL) && "could not open pbm");
	fscanf(f, "P4\n");
	assert(ftell(f)==3 && "no P4 header in pbm");
	int width=-1, height=-1;
	fscanf(f, "%d %d\n", &width, &height);
	assert(ftell(f)>=7 && "no width/height?");

	const int bytes_per_row = ((width+7)>>3);
	const int num_bytes = bytes_per_row * height;
	if (bytes_bufsz < num_bytes) {
		bytes_buf = (uint8_t*) malloc(num_bytes);
		bytes_bufsz = num_bytes;
	}
	assert(1 == fread(bytes_buf, num_bytes, 1, f));
	fclose(f);

	if (out_width) *out_width = width;
	if (out_height) *out_height = height;

	const int num_image_bytes = width*height*4;
	if (image_bufsz < num_image_bytes) {
		image_buf = (uint8_t*) malloc(num_image_bytes);
		image_bufsz = num_image_bytes;
	}

	uint8_t* im8 = (uint8_t*)malloc(width*height);

	uint8_t* pd = image_buf;
	uint8_t* pd2 = im8;
	uint8_t* ps = bytes_buf;
	for (int y=0; y<height; ++y) {
		int x=0;
		for (int n=0; n<bytes_per_row; ++n) {
			uint8_t s = *(ps++);
			const int x0=x;
			int mask = 1<<7;
			for (; (x<width) & ((x-x0)<8); ++x, mask>>=1) {
				int c;
				const int a=255;
				if (s&mask) {
					c=255;
				} else {
					c=0;
				}
				*(pd++)=c;
				*(pd++)=c;
				*(pd++)=c;
				*(pd++)=a;
				*(pd2++)=c;
			}
		}
	}
	assert((pd-image_buf) == num_image_bytes);
	assert((ps-bytes_buf) == num_bytes);
	printf("%d %d\n", num_image_bytes, num_bytes);

	GLuint texture;
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);

	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, image_buf);

	if (out_image) {
		*out_image = im8;
	} else {
		free(im8);
	}

	if (out_texture) *out_texture = texture;
}

#define MAX_TAG_SIZE 16

struct tag {
	int row,col;
	char tag[MAX_TAG_SIZE];
};

struct page {
	char* image_path;
	char* data_path;
	int width, height;
	uint8_t* image;
	GLuint texture;
	bool is_open;

	float display_scale;
	ImVec2 points[3];
	int row0, row1, col0, col1;
};

static int page_sample(struct page* page, int x, int y)
{
	if (!(0 <= x && x < page->width)) return 0;
	if (!(0 <= y && y < page->height)) return 0;
	return !!page->image[x + y*page->width];
}

#define MAX_NUM_PAGES (1<<10)

static struct {
	int num_pages;
	struct page pages[MAX_NUM_PAGES];
	float glyph_aspect_ratio;
	float glyph_u0;
	float glyph_v0;
	float glyph_u1;
	float glyph_v1;
	int cell_export_width;
	int cell_export_supersampling;
	char cell_export_prefix[1<<12];
	#if 0
	int cell_export_serial;
	#endif
} state;

static int get_cell_export_height(void)
{
	const float u01 = (state.glyph_u1 - state.glyph_u0);
	const float v01 = (state.glyph_v1 - state.glyph_v0);
	return (int)ceilf((float)state.cell_export_width / u01 / state.glyph_aspect_ratio * v01);
}

static int page_compar(const void* va, const void* vb)
{
	const struct page* pa = (struct page*) va;
	const struct page* pb = (struct page*) vb;
	const int d0 = strcmp(pa->image_path, pb->image_path);
	if (d0 != 0) return d0;
	return 0;
}

static const char* state_file_name = "maskinskrift.txt";

static void save_state(void)
{
	FILE* f = fopen(state_file_name, "w");
	assert((f != NULL) && "could not open file for writing");
	fprintf(f, "aspect %.6f\n", state.glyph_aspect_ratio);
	fprintf(f, "uv0 %.5f %.5f\n", state.glyph_u0, state.glyph_v0);
	fprintf(f, "uv1 %.5f %.5f\n", state.glyph_u1, state.glyph_v1);
	fprintf(f, "cell_export_width %d\n", state.cell_export_width);
	fprintf(f, "cell_export_supersampling %d\n", state.cell_export_supersampling);
	if (strlen(state.cell_export_prefix) > 0) {
		fprintf(f, "cell_export_prefix %s\n", state.cell_export_prefix);
	}
	#if 0
	fprintf(f, "cell_export_serial %d\n", state.cell_export_serial);
	#endif
	fclose(f);

	printf("saved %s\n", state_file_name);

	for (int i=0; i<state.num_pages; ++i) {
		struct page* page = &state.pages[i];
		FILE* f = fopen(page->data_path, "w");
		assert((f != NULL) && "could not open file for writing");
		fprintf(f, "display_scale %.5f\n", page->display_scale);
		fprintf(f, "A %.6f %.6f\n", page->points[0].x, page->points[0].y);
		fprintf(f, "B %.6f %.6f\n", page->points[1].x, page->points[1].y);
		fprintf(f, "C %.6f %.6f\n", page->points[2].x, page->points[2].y);
		fprintf(f, "col_range %d %d\n", page->col0, page->col1);
		fprintf(f, "row_range %d %d\n", page->row0, page->row1);
		fclose(f);
	}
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
		page->data_path = strcat(page->image_path, ".txt");

		FILE* f = fopen(page->data_path, "r");
		if (f == NULL) {
			page->display_scale = 1;
			page->col0 = 0;
			page->row0 = 0;
			page->col1 = 80;
			page->row1 = 35;
		} else {
			long cursor;
			CURSOR_RESET();
			while (!feof(f)) {
				char buf[1<<16];
				assert(fscanf(f, "%s", buf) >= 0);
				CURSOR_ADVANCE_AT_LEAST(1);
				if (0==strcmp("display_scale",buf)) {
					assert(fscanf(f, " %f\n", &page->display_scale) > 0);
					CURSOR_ADVANCE_AT_LEAST(3);
				} else if (0==strcmp("A",buf)) {
					assert(fscanf(f, " %f %f\n", &page->points[0].x, &page->points[0].y));
					CURSOR_ADVANCE_AT_LEAST(5);
				} else if (0==strcmp("B",buf)) {
					assert(fscanf(f, " %f %f\n", &page->points[1].x, &page->points[1].y));
					CURSOR_ADVANCE_AT_LEAST(5);
				} else if (0==strcmp("C",buf)) {
					assert(fscanf(f, " %f %f\n", &page->points[2].x, &page->points[2].y));
					CURSOR_ADVANCE_AT_LEAST(5);
				} else if (0==strcmp("col_range",buf)) {
					assert(fscanf(f, " %d %d\n", &page->col0, &page->col1));
					CURSOR_ADVANCE_AT_LEAST(5);
				} else if (0==strcmp("row_range",buf)) {
					assert(fscanf(f, " %d %d\n", &page->row0, &page->row1));
					CURSOR_ADVANCE_AT_LEAST(5);
				} else if (0==strcmp("tag",buf)) {
					assert(!"TODO tags"); // TODO
				} else {
					assert(!"bad page format");
				}
			}
			fclose(f);
		}

		load_texture_from_pbm(file.name, &page->image, &page->texture, &page->width, &page->height);

		printf("%s : %d x %d\n", file.name, page->width, page->height);
		//if (state.num_pages > 20) break; // XXX testing

	}
	tinydir_close(&dir);

	qsort(state.pages, state.num_pages, sizeof(state.pages[0]), page_compar);
}

static void fresh_state(void)
{
	memset(&state, 0, sizeof state);
	state.glyph_aspect_ratio = 0.4f;
	state.glyph_u1 = 1.0f;
	state.glyph_v1 = 1.0f;
}

static void restore_state(void)
{
	FILE* f = fopen(state_file_name, "r");
	if (f == NULL) {
		fresh_state();
		save_state();
	} else {
		long cursor;
		CURSOR_RESET();
		while (!feof(f)) {
			char buf[1<<16];
			assert(fscanf(f, "%s", buf) >= 0);
			CURSOR_ADVANCE_AT_LEAST(2);
			if (0==strcmp("aspect",buf)) {
				assert(fscanf(f, " %f\n", &state.glyph_aspect_ratio));
				CURSOR_ADVANCE_AT_LEAST(3);
			} else if (0==strcmp("uv0",buf)) {
				assert(fscanf(f, " %f %f\n", &state.glyph_u0, &state.glyph_v0));
				CURSOR_ADVANCE_AT_LEAST(5);
			} else if (0==strcmp("uv1",buf)) {
				assert(fscanf(f, " %f %f\n", &state.glyph_u1, &state.glyph_v1));
				CURSOR_ADVANCE_AT_LEAST(5);
			} else if (0==strcmp("cell_export_width",buf)) {
				assert(fscanf(f, " %d\n", &state.cell_export_width));
				CURSOR_ADVANCE_AT_LEAST(3);
			} else if (0==strcmp("cell_export_supersampling",buf)) {
				assert(fscanf(f, " %d\n", &state.cell_export_supersampling));
				CURSOR_ADVANCE_AT_LEAST(3);
			} else if (0==strcmp("cell_export_prefix",buf)) {
				assert(fscanf(f, " %s\n", state.cell_export_prefix));
				CURSOR_ADVANCE_AT_LEAST(2);
			#if 0
			} else if (0==strcmp("cell_export_serial",buf)) {
				assert(fscanf(f, " %d\n", &state.cell_export_serial));
				CURSOR_ADVANCE_AT_LEAST(3);
			#endif
			} else {
				assert(!"bad format");
			}
		}
		fclose(f);
	}
	populate_pages();
}

#if 0
static float deg2rad(float deg)
{
	return deg * (6.283185307179586f / 360.0f);
}
#endif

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

static struct page save_page;


// Main code
int main(int, char**)
{
	setlocale(LC_ALL, "");

	// Setup SDL
#ifdef _WIN32
	::SetProcessDPIAware();
#endif
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_GAMECONTROLLER) != 0)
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
	SDL_Window* window = SDL_CreateWindow("maskinskrift", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, (int)(1280 * main_scale), (int)(720 * main_scale), window_flags);
	if (window == nullptr) {
		printf("Error: SDL_CreateWindow(): %s\n", SDL_GetError());
		return -1;
	}

	SDL_GLContext gl_context = SDL_GL_CreateContext(window);
	SDL_GL_MakeCurrent(window, gl_context);
	SDL_GL_SetSwapInterval(1); // Enable vsync

	// Setup Dear ImGui context
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO(); (void)io;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;     // Enable Keyboard Controls
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;      // Enable Gamepad Controls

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

	// Our state
	bool show_demo_window = false;
	bool show_pages_window = true;
	ImVec4 clear_color = ImVec4(0.20f, 0.10f, 0.00f, 1.0f);

	// Main loop
	bool done = false;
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

		if (show_demo_window) ImGui::ShowDemoWindow(&show_demo_window);

		{
			ImGui::Begin("Main");

            ImGui::InputFloat("Aspect", &state.glyph_aspect_ratio, 0.0001f, 0.01f, "%.4f");
			if (state.glyph_aspect_ratio < 0.1f) state.glyph_aspect_ratio = 0.1f;
			if (state.glyph_aspect_ratio > 10.0f) state.glyph_aspect_ratio = 10.0f;

            ImGui::InputFloat("u0", &state.glyph_u0, 0.001f, 0.01f, "%.3f");
            ImGui::InputFloat("v0", &state.glyph_v0, 0.001f, 0.01f, "%.3f");
            ImGui::InputFloat("u1", &state.glyph_u1, 0.001f, 0.01f, "%.3f");
            ImGui::InputFloat("v1", &state.glyph_v1, 0.001f, 0.01f, "%.3f");

			ImGui::Checkbox("Pages Window", &show_pages_window);

			ImGui::InputInt("Cell export width", &state.cell_export_width);
			if (state.cell_export_width < 1) state.cell_export_width = 1;
			ImGui::InputInt("Cell export supersampling", &state.cell_export_supersampling);
			if (state.cell_export_supersampling < 1)  state.cell_export_supersampling = 1;
			if (state.cell_export_supersampling > 10) state.cell_export_supersampling = 10;
			const int cell_export_height = get_cell_export_height();
			ImGui::Text("Cell export height: %d", cell_export_height);
			ImGui::InputText("Cell export prefix", state.cell_export_prefix, sizeof state.cell_export_prefix);
			#if 0
			ImGui::InputInt("Cell export serial", &state.cell_export_serial);
			if (state.cell_export_serial < 0) state.cell_export_serial = 0;
			#endif

			ImGui::Checkbox("ImGui Demo Window", &show_demo_window);
			ImGui::Text("Application average %.3f ms/frame (%.1f FPS)", 1000.0f / io.Framerate, io.Framerate);
			ImGui::End();
		}

		if (show_pages_window) {
			ImGui::Begin("Pages", &show_pages_window);
			if (ImGui::BeginTable("table1", 3)) {
				for (int row=0; row<state.num_pages; ++row) {
					struct page* page = &state.pages[row];
					ImGui::PushID(row);
					ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%s", page->image_path);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%d x %d", page->width, page->height);
                    ImGui::TableSetColumnIndex(2);
					ImGui::Checkbox("Open", &page->is_open);
					ImGui::PopID();
				}
				ImGui::EndTable();
			}
			ImGui::End();
		}

		for (int i=0; i<state.num_pages; ++i) {
			struct page* page = &state.pages[i];
			if (!page->is_open) continue;
			ImGui::Begin(page->image_path, &page->is_open, ImGuiWindowFlags_HorizontalScrollbar);
			ImGui::InputFloat("Display scale", &page->display_scale, 0.01f, 0.1f, "%.2f");
			ImGui::InputInt("Col0", &page->col0);
			ImGui::InputInt("Col1", &page->col1);
			ImGui::InputInt("Row0", &page->row0);
			ImGui::InputInt("Row1", &page->row1);

			const float dscale = page->display_scale;

			const int NUM_POINTS = IM_ARRAYSIZE(page->points);
			static const float HUES[NUM_POINTS] = {0.00f, 0.33f, 0.67f};
			static const char* POINT_NAMES[NUM_POINTS] = {"A", "B", "C"};
			const int first_point = 2;
			{
				push_radio_color(0, 0);
				ImGui::RadioButton("-", &operation_index, 0);
				ImGui::SameLine();
				ImGui::RadioButton("Cell Export", &operation_index, 1);
				pop_radio_color();
				for (int i=0; i<NUM_POINTS; ++i) {
					ImGui::SameLine();
					push_radio_color(HUES[i], 0.7);
					ImGui::RadioButton(POINT_NAMES[i], &operation_index, i+first_point);
					pop_radio_color();
				}
				ImGui::SameLine(); ImGui::Text("Operating point");
			}

			ImGui::SameLine();
			if (ImGui::Button("Save")) memcpy(&save_page, page, sizeof *page);
			ImGui::SameLine();
			if (ImGui::Button("Restore")) {
				page->display_scale = save_page.display_scale;
				for (int i=0; i<3; ++i) page->points[i] = save_page.points[i];
				page->row0 = save_page.row0;
				page->row1 = save_page.row1;
				page->col0 = save_page.col0;
				page->col1 = save_page.col1;
			}

            ImGui::BeginChild("##CanvasChild", ImGui::GetContentRegionAvail(), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
			const ImVec2 p0 = ImGui::GetCursorScreenPos();
			const ImVec2 area_size = ImVec2(dscale * (float)page->width, dscale * (float)page->height);
			const ImVec2 p1 = ImVec2(p0.x+area_size.x, p0.y+area_size.y);

			bool drag, hover, click;
			ImVec2 mpos;
			if (operation_index == 0) {
				ImGui::Dummy(area_size);
			} else {
				ImGui::InvisibleButton("##Canvas", area_size);

				drag = ImGui::IsItemActive();
				hover = ImGui::IsItemHovered();
				click = hover && ImGui::IsMouseClicked(0);
				mpos = ImVec2(io.MousePos.x-p0.x, io.MousePos.y-p0.y);

				if (operation_index >= first_point && (click || drag)) {
					const int pi = operation_index - first_point;
					assert((0 <= pi) && (pi < NUM_POINTS));
					ImVec2* p = &page->points[pi];
					p->x = mpos.x / dscale;
					p->y = mpos.y / dscale;
				}
			}

			ImDrawList* draw_list = ImGui::GetWindowDrawList();
			draw_list->AddImage((ImTextureID)(intptr_t)page->texture, p0, p1);

			const ImVec2 A = page->points[0];
			const ImVec2 B = page->points[1];
			const ImVec2 C = page->points[2];

			const ImVec2 AB = ImVec2(B.x-A.x, B.y-A.y);
			const ImVec2 AC = ImVec2(C.x-A.x, C.y-A.y);

			const float x0 = p0.x + A.x*dscale;
			const float y0 = p0.y + A.y*dscale;

			const ImVec2 AB1 = ImVec2(
				AB.x / (float)page->col1,
				AB.y / (float)page->col1);
			const float udx = AB1.x * dscale;
			const float udy = AB1.y * dscale;
			const float sAB1 = sqrtf(AB1.x*AB1.x + AB1.y*AB1.y);
			const float rAC = 1.0f / sqrtf(AC.x*AC.x + AC.y*AC.y);
			const float ss = rAC * sAB1 / state.glyph_aspect_ratio;
			const ImVec2 AC1 = ImVec2(AC.x*ss, AC.y*ss);
			const float vdx = AC1.x * dscale;
			const float vdy = AC1.y * dscale;

			const int num_cols = (page->col1 - page->col0);
			const int num_rows = (page->row1 - page->row0);

			for (int row=page->row0; row<=page->row1; ++row) {
				const ImVec2 pp0 = ImVec2(
					x0 + vdx*row + udx*page->col0,
					y0 + vdy*row + udy*page->col0);
				const ImVec2 pp1 = ImVec2(
					pp0.x + udx*num_cols,
					pp0.y + udy*num_cols);
				draw_list->AddLine(pp0,pp1,(ImU32)ImColor(255,100,100,130));
			}
			for (int col=page->col0; col<=page->col1; ++col) {
				const ImVec2 pp0 = ImVec2(
					x0 + udx*col + vdx*page->row0,
					y0 + udy*col + vdy*page->row0);
				const ImVec2 pp1 = ImVec2(
					pp0.x + vdx*num_rows,
					pp0.y + vdy*num_rows);
				draw_list->AddLine(pp0,pp1,(ImU32)ImColor(255,255,100,130));
			}

			for (int i=0; i<NUM_POINTS; ++i) {
				const float r = 20;
				ImVec2* p = &page->points[i];
				ImVec2 pp = ImVec2(p0.x + p->x*dscale, p0.y + p->y*dscale);
				draw_list->AddCircleFilled(pp, r, (ImU32)ImColor::HSV(HUES[i], 0.9f, 0.9f, 0.6f));
			}

			if (operation_index == 1) {
				int is_valid, col, row;
				{
					const float ma = AB1.x;
					const float mb = AB1.y;
					const float mc = AC.x * rAC * sAB1 / state.glyph_aspect_ratio;
					const float md = AC.y * rAC * sAB1 / state.glyph_aspect_ratio;
					const float m = (ma*md - mb*mc);
					if (m == 0.0f) {
						is_valid = 0;
					} else {
						const float d = 1.0f / m;
						const float m1a = md*d;
						const float m1b = -mb*d;
						const float m1c = -mc*d;
						const float m1d = ma*d;
						const float ox = mpos.x / dscale - A.x;
						const float oy = mpos.y / dscale - A.y;
						const float u = ox*m1a + oy*m1c;
						const float v = ox*m1b + oy*m1d;
						col = floorf(u);
						row = floorf(v);
						is_valid = (page->col0 <= col && col < page->col1) && (page->row0 <= row && row < page->row1);
					}
				}

				if (is_valid) {
					const ImVec2 p1 = ImVec2(x0 + udx*(col+0) + vdx*(row+0), y0 + udy*(col+0) + vdy*(row+0));
					const ImVec2 p2 = ImVec2(x0 + udx*(col+1) + vdx*(row+0), y0 + udy*(col+1) + vdy*(row+0));
					const ImVec2 p3 = ImVec2(x0 + udx*(col+1) + vdx*(row+1), y0 + udy*(col+1) + vdy*(row+1));
					const ImVec2 p4 = ImVec2(x0 + udx*(col+0) + vdx*(row+1), y0 + udy*(col+0) + vdy*(row+1));
					draw_list->AddQuadFilled(p1,p2,p3,p4,(ImU32)ImColor::HSV(0.3f, 0.9f, 0.9f, ((SDL_GetTicks()/100)&1) ? 0.2f : 0.4f));
					if (click) {
						printf("%d %d\n", col, row);
						const int w = state.cell_export_width;
						const int h = get_cell_export_height();
						uint8_t* im = (uint8_t*)malloc(w*h);
						uint8_t* p = im;
						const int ns = state.cell_export_supersampling;
						const float u0 = state.glyph_u0;
						const float v0 = state.glyph_v0;
						const float u1 = state.glyph_u1;
						const float v1 = state.glyph_v1;
						for (int y=0; y<h; ++y) {
							for (int x=0; x<w; ++x) {
								unsigned sum = 0;
								for (int sy=0; sy<ns; ++sy) {
									for (int sx=0; sx<ns; ++sx) {
										float u = (float)col + u0 + (u1-u0) * ((float)(x*ns+sx) / (float)(ns*w));
										float v = (float)row + v0 + (v1-v0) * ((float)(y*ns+sy) / (float)(ns*h));
										float qx = A.x + u*AB1.x + v*AC1.x;
										float qy = A.y + u*AB1.y + v*AC1.y;
										if (page_sample(page, (int)roundf(qx), (int)roundf(qy))) ++sum;
									}
								}
								int v = (sum*255)/(ns*ns);
								if (v>255) v=255;
								*(p++) = v;
							}
						}

						tinydir_dir dir;
						tinydir_open(&dir, ".");;
						const size_t lp = strlen(state.cell_export_prefix);
						int next_serial = 0;
						for (; dir.has_next; tinydir_next(&dir)) {
							tinydir_file file;
							tinydir_readfile(&dir, &file);
							if (file.is_dir) continue;
							if (0 != strcmp("png", file.extension)) continue;
							const size_t ln = strlen(file.name);
							if (ln != (lp+8)) continue;
							if (0 != memcmp(file.name, state.cell_export_prefix, lp)) continue;
							int i,m;
							int file_serial = 0;
							for (i=0,m=1000; i<4; ++i,m/=10) {
								char c = file.name[lp+i];
								if (!(('0' <= c) && (c <= '9'))) {
									break;
								}
								file_serial += (c-'0') * m;
							}
							if (i!=4) continue;
							if (file_serial >= next_serial) next_serial = file_serial + 1;

						}
						tinydir_close(&dir);

						char path[1<<13];
						//snprintf(path, sizeof path, "%s%.4d.png", state.cell_export_prefix, state.cell_export_serial);
						snprintf(path, sizeof path, "%s%.4d.png", state.cell_export_prefix, next_serial);
						assert(stbi_write_png(path, w, h, 1, im, w));
						free(im);
						//++state.cell_export_serial;
					}
				}
			}

            ImGui::EndChild();
			ImGui::End();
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
