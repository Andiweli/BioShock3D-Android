SRC=../app/src/main/cpp/brew
CFLAGS=-O2 -g -Wall -Wno-unused-function -no-pie -fno-pie -DCPU_HISTORY
OBJS=$(SRC)/cpu.c $(SRC)/rt_core.c $(SRC)/helper.c $(SRC)/shell.c $(SRC)/display.c $(SRC)/files.c $(SRC)/heap.c $(SRC)/image.c $(SRC)/png.c $(SRC)/sound.c $(SRC)/rt_fault.c host_main.c
host: $(OBJS) $(SRC)/*.h
	gcc $(CFLAGS) -o host $(OBJS) -lm -lz
