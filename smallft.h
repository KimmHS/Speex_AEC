/** Compute tables for an FFT */
void *spx_fft_init(int size);

/** Destroy tables for an FFT */
void spx_fft_destroy(void *table);

/** Forward (real to half-complex) transform */
void spx_fft(void *table, float *in, float *out);

/** Backward (half-complex to real) transform */
void spx_ifft(void *table, float *in, float *out);


/** Discrete Rotational Fourier Transform lookup */
struct drft_lookup{
  int n;
  float *trigcache;
  int *splitcache;
};

extern void spx_drft_forward(struct drft_lookup *l,float *data);
extern void spx_drft_backward(struct drft_lookup *l,float *data);
extern void spx_drft_init(struct drft_lookup *l,int n);
extern void spx_drft_clear(struct drft_lookup *l);
