typedef struct {
   int *bank_left;
   int *bank_right;
   float *filter_left;
   float *filter_right;

   float *scaling;

   int nb_banks;
   int len;
} FilterBank;


FilterBank *filterbank_new(int banks, float sampling, int len, int type);

void filterbank_destroy(FilterBank *bank);

void filterbank_compute_bank32(FilterBank *bank, float *ps, float *mel);

void filterbank_compute_psd16(FilterBank *bank, float *mel, float *psd);

