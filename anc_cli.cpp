#include <stdio.h>

void SignalProcessing(char *inFileName);

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "Usage: %s <input.wav>\n", argv[0]);
		return 2;
	}
	SignalProcessing(argv[1]);
	return 0;
}

