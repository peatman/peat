#
# This file is part of PEAT (Performance Estimation & Analysing Toolkit).
# Copyright (C) 2026 by Alex Knyazev
#
# PEAT is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# PEAT is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with PEAT.  If not, see <https://www.gnu.org/licenses/>.
#

#ZLIBHOME=$(ZLIB_PATH)
#ZLIBINCLUDE=-I$(ZLIBHOME)/include
#ZLIBLIB=$(ZLIBHOME)/lib/libz.a
ZLIBLIB=-lz

INCLUDES=-I../../common -I. $(ZLIBINCLUDE)
TARGET=serial
COMMON_FLAGS=-O3 -std=c++20 -fopenmp

EXECUTABLE=ctt

CXX=g++
CXXFLAGS=-g -O2 -W -Wall -Wnon-virtual-dtor -Wold-style-cast -Wctor-dtor-privacy -fopenmp $(COMMON_FLAGS) $(INCLUDES)

#-Wunreachable-code

.SUFFIXES: .cpp .o .h

MAIN_FILES = tempdebug tevent ctt 
COMMON_FILES = file_io func_id utils common_types ptp communicators model_id

OBJECTS=$(addsuffix .o, $(MAIN_FILES)) $(addsuffix .o, $(COMMON_FILES)) main.o

$(EXECUTABLE): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $(OBJECTS) $(ZLIBLIB) -o $@

# headers every object was built from, written by the compiler next to it (.d); the Makefile itself: its flags may have changed
DEPFLAGS=-MMD -MP
$(OBJECTS): Makefile
-include $(OBJECTS:.o=.d)

%.o : ../../common/%.cpp
	$(CXX) -c $(CXXFLAGS) $(DEPFLAGS) $< -o $@

%.o : %.cpp
	$(CXX) -c $(CXXFLAGS) $(DEPFLAGS) $< -o $@

clean:
	rm -f $(OBJECTS) $(OBJECTS:.o=.d) $(EXECUTABLE) mpi_func_ids.h

install: $(EXECUTABLE)
	(mkdir -p ../../../bin; mv $(EXECUTABLE) ../../../bin/$(EXECUTABLE);)

