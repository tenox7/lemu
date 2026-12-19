# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# SPDX-License-Identifier: GPL-2.0-or-later
#
# radeontest, for Mac OS X 10.3 with the Xcode Tools (gcc 3.3).

CC = cc
CFLAGS = -O1 -Wall -fpascal-strings
FRAMEWORKS = -framework Cocoa -framework Carbon -framework OpenGL \
             -framework ApplicationServices
OBJS = main.o util.o gl.o glrun.o d2.o

radeontest: $(OBJS)
	$(CC) -o $@ $(OBJS) $(FRAMEWORKS)

%.o: %.m rt.h
	$(CC) $(CFLAGS) -c $<

%.o: %.c rt.h
	$(CC) $(CFLAGS) -c $<

clean:
	rm -f radeontest $(OBJS)
