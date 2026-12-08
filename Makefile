EE_BIN = arena_shooter.elf
EE_OBJS = main.o
EE_LIBS = -lgskit -ldmakit -lpad -lc -lm -lkernel
EE_CFLAGS += -O2 -Wall

all: $(EE_BIN)

clean:
	rm -f $(EE_BIN) $(EE_OBJS)

ifeq ($(PS2SDK),)
$(error PS2SDK nao definido. Use o container ps2dev/ps2dev ou instale o ps2sdk)
endif
include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal
