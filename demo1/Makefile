# Makefile for compiing saber library for data acquisition with polaris

CC = g++ -pg # -g

NAME = random
LIBNAME = lib$(NAME).so


CPP_FILES = $(wildcard src/*.cpp)
OBJ_FILES = $(patsubst %.cpp, %.o, $(CPP_FILES))


CFLAGS = -Wall -std=c++0x -fPIC -I./include

PREFIX ?= /usr/local
PLRS_FLAGS = -I$(PREFIX)/include/polaris
LD_POLARIS = -L$(PREFIX)/lib -lpolaris


all : lib

lib : ./lib/$(LIBNAME)

./lib/$(LIBNAME) : $(OBJ_FILES)
	@echo "linking $@"
	@mkdir -p ./lib
	@$(CC) -fPIC -shared -Wl,-soname,$(LIBNAME) -o $@ $^ ${LD_POLARIS}

%.o : %.cpp
	@echo "compiling $@"
	@$(CC) $(CFLAGS) $(PLRS_FLAGS) -c $^ -o $@

clean:
	@echo "cleaning..."
	@-rm ${OBJ_FILES} > /dev/null 2>&1
	@-rm ./lib/${LIBNAME} > /dev/null 2>&1
