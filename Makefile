CC     = gcc
CFLAGS = -Wall -Wextra -std=c11 -g

all: minishell

minishell: minishell.c
	$(CC) $(CFLAGS) minishell.c -o minishell

run: minishell
	./minishell

clean:
	rm -f minishell

.PHONY: all run clean