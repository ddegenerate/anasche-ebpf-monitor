APP = anasche
BPF_C = $(APP).bpf.c
BPF_OBJ = $(APP).bpf.o
USER_CPP = $(APP).cpp
SKEL_H = $(APP).skel.h

all: $(APP)

$(BPF_OBJ): $(BPF_C) anasche.h
	clang -g -O2 -target bpf -D__TARGET_ARCH_x86 -I/usr/include/x86_64-linux-gnu -c $(BPF_C) -o $(BPF_OBJ)

$(SKEL_H): $(BPF_OBJ)
	bpftool gen skeleton $(BPF_OBJ) > $(SKEL_H)

# 新增 -lncurses（TUI库）和 -pthread（std::thread）
$(APP): $(USER_CPP) $(SKEL_H) anasche.h
	g++ -g -O2 -Wall -std=c++17 $(USER_CPP) -o $(APP) -lbpf -lelf -lz -lncursesw -pthread

run: $(APP)
	sudo -v && sudo ./$(APP) $(ARGS)

clean:
	rm -f $(APP) $(BPF_OBJ) $(SKEL_H)
