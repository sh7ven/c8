EX = /tmp/c8
ROM = ./octojam5title.ch8

all: src.c
	@gcc -O3 -Wall -Wextra -Werror -std=c99 src.c -o $(EX)
	@echo "Compiled."
	@$(EX) $(ROM)

clean: $(EX)
	rm $(EX)
