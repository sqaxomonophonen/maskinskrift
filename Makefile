CC="$(CXX)" # hack so it uses c++ for linking *.o

#CPPFLAGS+=-O0 -g
CPPFLAGS+=-O3
CPPFLAGS+=-Wall
CPPFLAGS+=$(shell sdl2-config --cflags)
LDLIBS+=$(shell sdl2-config --libs)

CFLAGS+=-I/usr/local/include/GL
LDLIBS+=-lGL

LDLIBS+=-lm

IMGUI_OBJS=imgui.o imgui_demo.o imgui_draw.o imgui_impl_opengl2.o imgui_impl_sdl2.o imgui_tables.o imgui_widgets.o

main: main.o $(IMGUI_OBJS)

clean:
	rm -f *.o main
