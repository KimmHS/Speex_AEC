#include "echo.h"
#include "smallft.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#define WORD2INT(x) ((x) < -32767.5f ? -32768 : ((x) > 32766.5f ? 32767 : floor(.5+(x))))  
#define min(a,b) ((a) < (b) ? (a) : (b))
#define max(a,b) ((a) > (b) ? (a) : (b))
#define M_PI           3.14159265358979323846


static const float MIN_LEAK = .005f;

static const float VAR1_SMOOTH = .36f;
static const float VAR2_SMOOTH = .7225f;
static const float VAR1_UPDATE = .5f;
static const float VAR2_UPDATE = .25f;
static const float VAR_BACKTRACK = 4.f;

void speex_echo_get_residual(SpeexEchoState *st, float *Yout, int len);


/** Speex echo cancellation state. */
struct SpeexEchoState_ {
   int frame_size;           /**< Number of samples processed each time */
   int window_size;
   int M;
   int cancel_count;
   int adapted;
   int saturated;
   int screwed_up;

   __int32 sampling_rate;
   float spec_average;
   float beta0;
   float beta_max;
   float sum_adapt;
   float leak_estimate;
   
   float *e;
   float *x;      /* Far-end input buffer (2N) */
   float *X;      /* Far-end buffer (M+1 frames) in frequency domain */
   float *input;
   float *y; 
   float *last_y;
   float *Y;
   float *E;
   float *PHI;
   float *W;      /* (Background) filter weights */

   float *foreground; /* Foreground filter weights */
   float  Davg1;  /* 1st recursive average of the residual power difference */
   float  Davg2;  /* 2nd recursive average of the residual power difference */
   float   Dvar1;  /* Estimated variance of 1st estimator */
   float   Dvar2;  /* Estimated variance of 2nd estimator */

   float *power;  /* Power of the far-end signal */
   float  *power_1;/* Inverse power of far-end */
   float *wtmp;

   float *Rf;
   float *Yf; 
   float *Xf;
   float *Eh;
   float *Yh;
   float   Pey;
   float   Pyy;
   float *window;
   float *prop;
   void *fft_table;
   float memX, memD, memE;
   float preemph;
   float notch_radius;
   float *notch_mem;

};

/* Simple binary format for exporting/importing converged filter state. */
#pragma pack(push, 1)
typedef struct
{
   char magic[8];          /* "SPXAECF1" */
   uint32_t version;       /* 1 */
   uint32_t sampling_rate;
   uint32_t frame_size;
   uint32_t window_size;
   uint32_t M;
   uint32_t filter_length; /* M * frame_size */
   float leak_estimate;
   float sum_adapt;
   uint32_t adapted;
   uint32_t reserved;
} SpeexEchoFilterStateHeader;
#pragma pack(pop)

static int speex_echo_filter_state_bytes(const SpeexEchoState *st)
{
   int N = st->window_size;
   int M = st->M;
   int frame_size = st->frame_size;
   int floats = 0;
   floats += M * N;                 /* W */
   floats += M * N;                 /* foreground */
   floats += M;                     /* prop */
   floats += (frame_size + 1);      /* power */
   floats += (frame_size + 1);      /* power_1 */
   return (int)sizeof(SpeexEchoFilterStateHeader) + floats * (int)sizeof(float);
}

int speex_echo_get_filter_state_size(const SpeexEchoState *st)
{
   if (!st) return -1;
   if (sizeof(float) != 4) return -1;
   return speex_echo_filter_state_bytes(st);
}

int speex_echo_export_filter_state(const SpeexEchoState *st, void *out, int out_bytes)
{
   int need;
   SpeexEchoFilterStateHeader hdr;
   uint8_t *p = (uint8_t *)out;
   int N, M, frame_size;
   size_t bytes;

   if (!st || !out) return -1;
   if (sizeof(float) != 4) return -1;
   need = speex_echo_filter_state_bytes(st);
   if (out_bytes < need) return -1;

   memset(&hdr, 0, sizeof(hdr));
   memcpy(hdr.magic, "SPXAECF1", 7);
   hdr.version = 1;
   hdr.sampling_rate = (uint32_t)st->sampling_rate;
   hdr.frame_size = (uint32_t)st->frame_size;
   hdr.window_size = (uint32_t)st->window_size;
   hdr.M = (uint32_t)st->M;
   hdr.filter_length = (uint32_t)(st->M * st->frame_size);
   hdr.leak_estimate = st->leak_estimate;
   hdr.sum_adapt = st->sum_adapt;
   hdr.adapted = (uint32_t)st->adapted;

   memcpy(p, &hdr, sizeof(hdr));
   p += sizeof(hdr);

   N = st->window_size;
   M = st->M;
   frame_size = st->frame_size;

   bytes = (size_t)(M * N) * sizeof(float);
   memcpy(p, st->W, bytes); p += bytes;
   memcpy(p, st->foreground, bytes); p += bytes;

   bytes = (size_t)M * sizeof(float);
   memcpy(p, st->prop, bytes); p += bytes;

   bytes = (size_t)(frame_size + 1) * sizeof(float);
   memcpy(p, st->power, bytes); p += bytes;
   memcpy(p, st->power_1, bytes); p += bytes;

   return need;
}

int speex_echo_import_filter_state(SpeexEchoState *st, const void *in, int in_bytes)
{
   int need;
   SpeexEchoFilterStateHeader hdr;
   const uint8_t *p = (const uint8_t *)in;
   int N, M, frame_size;
   size_t bytes;

   if (!st || !in) return -1;
   if (sizeof(float) != 4) return -1;
   need = speex_echo_filter_state_bytes(st);
   if (in_bytes < (int)sizeof(hdr)) return -1;

   memcpy(&hdr, p, sizeof(hdr));
   if (memcmp(hdr.magic, "SPXAECF1", 7) != 0) return -1;
   if (hdr.version != 1) return -1;
   if (hdr.sampling_rate != (uint32_t)st->sampling_rate) return -1;
   if (hdr.frame_size != (uint32_t)st->frame_size) return -1;
   if (hdr.window_size != (uint32_t)st->window_size) return -1;
   if (hdr.M != (uint32_t)st->M) return -1;
   if (hdr.filter_length != (uint32_t)(st->M * st->frame_size)) return -1;

   if (in_bytes < need) return -1;
   p += sizeof(hdr);

   N = st->window_size;
   M = st->M;
   frame_size = st->frame_size;

   bytes = (size_t)(M * N) * sizeof(float);
   memcpy(st->W, p, bytes); p += bytes;
   memcpy(st->foreground, p, bytes); p += bytes;

   bytes = (size_t)M * sizeof(float);
   memcpy(st->prop, p, bytes); p += bytes;

   bytes = (size_t)(frame_size + 1) * sizeof(float);
   memcpy(st->power, p, bytes); p += bytes;
   memcpy(st->power_1, p, bytes); p += bytes;

   st->leak_estimate = hdr.leak_estimate;
   st->sum_adapt = hdr.sum_adapt;
   st->adapted = (int)hdr.adapted;

   return 0;
}

static __inline void filter_dc_notch16(const __int16 *in, float radius, float *out, int len, float *mem, int stride)
{
   int i;
   float den2;

   den2 = radius*radius + .7*(1-radius)*(1-radius);
  
   for (i=0;i<len;i++)
   {
      float vin = in[i*stride];
      float vout = mem[0] + vin;

      mem[0] = mem[1] + 2*(-vin + radius*vout);

      mem[1] = vin - den2 * vout;
      out[i] = radius * vout;
   }
}


static __inline float mdf_inner_prod(const float *x, const float *y, int len)
{
   float sum=0;
   len >>= 1;
   while(len--)
   {
      float part=0;
      part = part + (float)(*x++)*(float)(*y++);
      part = part + (float)(*x++)*(float)(*y++);
      
      sum = sum + part;
   }
   return sum;
}

/** Compute power spectrum of a half-complex (packed) vector */
static __inline void power_spectrum(const float *X, float *ps, int N)
{
   int i, j;
   ps[0]=(float)(X[0])*(float)(X[0]);
   for (i=1,j=1;i<N-1;i+=2,j++)
   {
      ps[j] =  (float)(X[i])*(float)(X[i]) + (float)(X[i+1])*(float)(X[i+1]);
   }
   ps[j]=(float)(X[i])*(float)(X[i]);
}

/** Compute power spectrum of a half-complex (packed) vector and accumulate */
static __inline void power_spectrum_accum(const float *X, float *ps, int N)
{
   int i, j;
   ps[0]+=(float)(X[0])*(float)(X[0]);
   for (i=1,j=1;i<N-1;i+=2,j++)
   {
      ps[j] +=  (float)(X[i])*(float)(X[i]) + (float)(X[i+1])*(float)(X[i+1]);
   }
   ps[j]+=(float)(X[i])*(float)(X[i]);
}

/** Compute cross-power spectrum of a half-complex (packed) vectors and add to acc */
static __inline void spectral_mul_accum(const float *X, const float *Y, float *acc, int N, int M)
{
   int i,j;
   for (i=0;i<N;i++)
      acc[i] = 0;
   for (j=0;j<M;j++)
   {
      acc[0] += X[0]*Y[0];
      for (i=1;i<N-1;i+=2)
      {
         acc[i] += (X[i]*Y[i] - X[i+1]*Y[i+1]);
         acc[i+1] += (X[i+1]*Y[i] + X[i]*Y[i+1]);
      }
      acc[i] += X[i]*Y[i];
      X += N;
      Y += N;
   }
}


/** Compute weighted cross-power spectrum of a half-complex (packed) vector with conjugate */
static __inline void weighted_spectral_mul_conj(const float *w, const float p, const float *X, const float *Y, float *prod, int N)
{
   int i, j;
   float W;
   W = p * w[0];
   prod[0] = W * (float)(X[0])*(float)(Y[0]);
   for (i=1,j=1;i<N-1;i+=2,j++)
   {
      W = p * w[j];
      prod[i] = W * ((float)(X[i])*(float)(Y[i]) + (float)(X[i+1])*(float)(Y[i+1]));
      prod[i+1] = W * ((float)(-X[i+1])*(float)(Y[i]) + (float)(X[i])*(float)(Y[i+1]));
   }
   W = p * w[j];
   prod[i] = W * (float)(X[i])*(float)(Y[i]);
}

static __inline void mdf_adjust_prop(const float *W, int N, int M, int P, float *prop)
{
   int i, j, p;
   float max_sum = 1;
   float prop_sum = 1;
   for (i=0;i<M;i++)
   {
      float tmp = 1;
      for (p=0;p<P;p++)
         for (j=0;j<N;j++)
            tmp += (float)(W[p*N*M + i*N+j])*(float)(W[p*N*M + i*N+j]);

      prop[i] = sqrt(tmp);
      if (prop[i] > max_sum)
         max_sum = prop[i];
   }
   for (i=0;i<M;i++)
   {
      prop[i] += .1f * max_sum;
      prop_sum += prop[i];
   }
   for (i=0;i<M;i++)
   {
      prop[i] = (float)((float)(.99f)*(float)(prop[i])) / (float)(prop_sum);
   }
}

/** Creates a new echo canceller state */
SpeexEchoState *speex_echo_state_init(int frame_size, int filter_length, int sampleRate)
{
   int i,N,M;
   SpeexEchoState *st = (SpeexEchoState *)calloc(sizeof(SpeexEchoState),1);

   st->frame_size = frame_size;
   st->window_size = 2*frame_size;
   N = st->window_size;
   M = st->M = (filter_length+st->frame_size-1)/frame_size;
   st->cancel_count=0;
   st->sum_adapt = 0;
   st->saturated = 0;
   st->screwed_up = 0;
   st->sampling_rate = sampleRate;
   st->spec_average = (float)(st->frame_size) / (float)(st->sampling_rate);

   st->beta0 = (2.0f*st->frame_size)/st->sampling_rate;
   st->beta_max = (.5f*st->frame_size)/st->sampling_rate;

   st->leak_estimate = 0;

   st->fft_table = spx_fft_init(N);
   
   st->e = (float*)calloc(N*sizeof(float),1);
   st->x = (float*)calloc(N*sizeof(float),1);
   st->input = (float*)calloc(st->frame_size*sizeof(float),1);
   st->y = (float*)calloc(N*sizeof(float),1);
   st->last_y = (float*)calloc(N*sizeof(float),1);
   st->Yf = (float*)calloc((st->frame_size+1)*sizeof(float),1);
   st->Rf = (float*)calloc((st->frame_size+1)*sizeof(float),1);
   st->Xf = (float*)calloc((st->frame_size+1)*sizeof(float),1);
   st->Yh = (float*)calloc((st->frame_size+1)*sizeof(float),1);
   st->Eh = (float*)calloc((st->frame_size+1)*sizeof(float),1);

   st->X = (float*)calloc((M+1)*N*sizeof(float),1);
   st->Y = (float*)calloc(N*sizeof(float),1);
   st->E = (float*)calloc(N*sizeof(float),1);
   st->W = (float*)calloc(M*N*sizeof(float),1);

   st->foreground = (float*)calloc(M*N*sizeof(float),1);

   st->PHI = (float*)calloc(N*sizeof(float),1);
   st->power = (float*)calloc((frame_size+1)*sizeof(float),1);
   st->power_1 = (float*)calloc((frame_size+1)*sizeof(float),1);
   st->window = (float*)calloc(N*sizeof(float),1);
   st->prop = (float*)calloc(M*sizeof(float),1);
   st->wtmp = (float*)calloc(N*sizeof(float),1);

   for (i=0;i<N;i++)
      st->window[i] = .5-.5*cos(2*M_PI*i/N);
   for (i=0;i<=st->frame_size;i++)
      st->power_1[i] = 1.f;
   for (i=0;i<N*M;i++)
      st->W[i] = 0;
   {
      float sum = 0;
      /* Ratio of ~10 between adaptation rate of first and last block */
      float decay = exp(-((float)(2.4) / (float)(M)));
      st->prop[0] = .7;
      sum = st->prop[0];
      for (i=1;i<M;i++)
      {
         st->prop[i] = st->prop[i-1] * decay;
         sum = sum + st->prop[i];
      }
      for (i=M-1;i>=0;i--)
      {
         st->prop[i] = (float)((float)(.8f)*(float)(st->prop[i])) / (float)(sum);
      }
   }
   
   st->preemph = .9;
   if (st->sampling_rate<12000)
      st->notch_radius = .9;
   else if (st->sampling_rate<24000)
      st->notch_radius = .982;
   else
      st->notch_radius = .992;

   st->notch_mem = (float*)calloc(2*sizeof(float),1);
   st->adapted = 0;
   st->Pey = st->Pyy = 1.f;
   

   st->Davg1 = st->Davg2 = 0;
   st->Dvar1 = st->Dvar2 = 0.f;
   
   return st;
}

/** Resets echo canceller state */
void speex_echo_state_reset(SpeexEchoState *st)
{
   int i, M, N;
   st->cancel_count=0;
   st->screwed_up = 0;
   N = st->window_size;
   M = st->M;
   for (i=0;i<N*M;i++)
      st->W[i] = 0;

   for (i=0;i<N*M;i++)
      st->foreground[i] = 0;

   for (i=0;i<N*(M+1);i++)
      st->X[i] = 0;
   for (i=0;i<=st->frame_size;i++)
   {
      st->power[i] = 0;
      st->power_1[i] = 1.f;
      st->Eh[i] = 0;
      st->Yh[i] = 0;
   }
   for (i=0;i<st->frame_size;i++)
   {
      st->last_y[i] = 0;
   }
   for (i=0;i<N;i++)
   {
      st->E[i] = 0;
   }
   for (i=0;i<N;i++)
   {
      st->x[i] = 0;
   }
   for (i=0;i<2;i++)
      st->notch_mem[i] = 0;

   st->memD=st->memE=0;

   st->memX=0;

   st->saturated = 0;
   st->adapted = 0;
   st->sum_adapt = 0;
   st->Pey = st->Pyy = 1.f;

   st->Davg1 = st->Davg2 = 0;
   st->Dvar1 = st->Dvar2 = 0.f;
}

/** Destroys an echo canceller state */
void speex_echo_state_destroy(SpeexEchoState *st)
{
   spx_fft_destroy(st->fft_table);

   free(st->e);
   free(st->x);
   free(st->input);
   free(st->y);
   free(st->last_y);
   free(st->Yf);
   free(st->Rf);
   free(st->Xf);
   free(st->Yh);
   free(st->Eh);

   free(st->X);
   free(st->Y);
   free(st->E);
   free(st->W);

   free(st->foreground);

   free(st->PHI);
   free(st->power);
   free(st->power_1);
   free(st->window);
   free(st->prop);
   free(st->wtmp);

   free(st->notch_mem);

   free(st);
}


/** Performs echo cancellation on a frame */
void speex_echo_cancellation(SpeexEchoState *st, const __int16 *in, const __int16 *far_end, __int16 *out)
{
   int i,j;
   int N,M;
   float Syy,See,Sxx,Sdd, Sff;

   float Dbf;
   int update_foreground;

   float Sey;
   float ss, ss_1;
   float Pey = 1.f, Pyy=1.f;
   float alpha, alpha_1;
   float RER;
   float tmp32;
   
   N = st->window_size;
   M = st->M;

   st->cancel_count++;

   ss=.35/M;
   ss_1 = 1-ss;


   /* Apply a notch filter to make sure DC doesn't end up causing problems */
   filter_dc_notch16(in, st->notch_radius, st->input, st->frame_size, st->notch_mem, 1);
   /* Copy input data to buffer and apply pre-emphasis */
   for (i=0;i<st->frame_size;i++)
   {
	   float tmp32;
	   tmp32 = st->input[i] - st->preemph * st->memD;

	   st->memD = st->input[i];
	   st->input[i] = tmp32;
   }


   for (i=0;i<st->frame_size;i++)
   {
	   float tmp32;
	   st->x[i] = st->x[i+st->frame_size];
	   tmp32 = far_end[i] - st->preemph * st->memX;

	   st->x[i+st->frame_size] = tmp32;
	   st->memX = far_end[i];
   }

   
   /* Shift memory: this could be optimized eventually*/
   for (j=M-1;j>=0;j--)
   {
	   for (i=0;i<N;i++)
		   st->X[(j+1)*N+i] = st->X[j*N+i];
   }
   /* Convert x (echo input) to frequency domain */
   spx_fft(st->fft_table, st->x, st->X);

   
   Sxx = 0;
   Sxx += mdf_inner_prod(st->x+st->frame_size, st->x+st->frame_size, st->frame_size);
   power_spectrum_accum(st->X, st->Xf, N);
   
   
   Sff = 0;  
   /* Compute foreground filter */
   spectral_mul_accum(st->X, st->foreground, st->Y, N, M);
   spx_ifft(st->fft_table, st->Y, st->e);
   for (i=0;i<st->frame_size;i++)
	   st->e[i] = st->input[i] - st->e[i+st->frame_size];
   Sff += mdf_inner_prod(st->e, st->e, st->frame_size);


   /* Adjust proportional adaption rate */
   if (st->adapted)
      mdf_adjust_prop (st->W, N, M, 1, st->prop);
   /* Compute weight gradient */
   if (st->saturated == 0)
   {
	   for (j=M-1;j>=0;j--)
	   {
		   weighted_spectral_mul_conj(st->power_1, st->prop[j], &st->X[(j+1)*N], st->E, st->PHI, N);
		   for (i=0;i<N;i++)
			   st->W[j*N + i] += st->PHI[i];
	   }
   } else {
      st->saturated--;
   }
   
   /* Update weight to prevent circular convolution (MDF / AUMDF) */
   for (j=0;j<M;j++)
   {
	   /* This is a variant of the Alternatively Updated MDF (AUMDF) */
	   if (j==0 || st->cancel_count%(M-1) == j-1)
	   {
		   spx_ifft(st->fft_table, &st->W[j*N], st->wtmp);
		   for (i=st->frame_size;i<N;i++)
		   {
			   st->wtmp[i]=0;
		   }
		   spx_fft(st->fft_table, st->wtmp, &st->W[j*N]);
	   }
   }

   for (i=0;i<=st->frame_size;i++)
      st->Rf[i] = st->Yf[i] = st->Xf[i] = 0;
      
   Dbf = 0;
   See = 0;    

   spectral_mul_accum(st->X, st->W, st->Y, N, M);
   spx_ifft(st->fft_table, st->Y, st->y);
   for (i=0;i<st->frame_size;i++)
	   st->e[i] = st->e[i+st->frame_size] - st->y[i+st->frame_size];
   Dbf += 10+mdf_inner_prod(st->e, st->e, st->frame_size);
   for (i=0;i<st->frame_size;i++)
	   st->e[i] = st->input[i] - st->y[i+st->frame_size];
   See += mdf_inner_prod(st->e, st->e, st->frame_size);


   /* Logic for updating the foreground filter */
   /* For two time windows, compute the mean of the energy difference, as well as the variance */
   st->Davg1 = .6f * st->Davg1 + .4f * (Sff - See);
   st->Davg2 = .85f * st->Davg2 + .15f * (Sff - See);
   st->Dvar1 = VAR1_SMOOTH * st->Dvar1 + .4f * Sff * .4f * Dbf;
   st->Dvar2 = VAR2_SMOOTH * st->Dvar2 + .15f * Sff * .15f * Dbf;
   
   update_foreground = 0;
   /* Check if we have a statistically significant reduction in the residual echo */
   /* Note that this is *not* Gaussian, so we need to be careful about the longer tail */
   if ((Sff - See) * fabsf(Sff - See) > Sff * Dbf)
      update_foreground = 1;
   else if (st->Davg1 * fabsf(st->Davg1) > VAR1_UPDATE * st->Dvar1)
      update_foreground = 1;
   else if (st->Davg2 * fabsf(st->Davg2) > VAR2_UPDATE * st->Dvar2)
      update_foreground = 1;
   
   if (update_foreground)
   {
	   st->Davg1 = st->Davg2 = 0;
	   st->Dvar1 = st->Dvar2 = 0.f;
	   /* Copy background filter to foreground filter */
	   for (i=0;i<N*M;i++)
		   st->foreground[i] = st->W[i];
	   /* Apply a smooth transition so as to not introduce blocking artifacts */
	   for (i=0;i<st->frame_size;i++)
		   st->e[i+st->frame_size] = st->window[i+st->frame_size] * st->e[i+st->frame_size] + st->window[i] * st->y[i+st->frame_size];
   } else {
	   int reset_background=0;
	   /* Otherwise, check if the background filter is significantly worse */
		   if (-(Sff- See) * fabsf(Sff - See) > VAR_BACKTRACK * Sff * Dbf)
			   reset_background = 1;
		   if (-(st->Davg1) * fabsf(st->Davg1) > VAR_BACKTRACK * st->Dvar1)
			   reset_background = 1;
		   if (-(st->Davg2) * fabsf(st->Davg2) > VAR_BACKTRACK * st->Dvar2)
			   reset_background = 1;
	   if (reset_background)
	   {
		   /* Copy foreground filter to background filter */
		   for (i=0;i<N*M;i++)
			   st->W[i] = st->foreground[i];
		   /* We also need to copy the output so as to get correct adaptation */
		   for (i=0;i<st->frame_size;i++)
			   st->y[i+st->frame_size] = st->e[i+st->frame_size];
		   for (i=0;i<st->frame_size;i++)
			   st->e[i] = st->input[i] - st->y[i+st->frame_size];

		   See = Sff;
		   st->Davg1 = st->Davg2 = 0;
		   st->Dvar1 = st->Dvar2 = 0.f;
	   }
   }

   Sey = Syy = Sdd = 0;  
   
   /* Compute error signal (for the output with de-emphasis) */ 
   for (i=0;i<st->frame_size;i++)
   {
	   float tmp_out;
	   tmp_out = st->input[i] - st->e[i+st->frame_size];

	   tmp_out = tmp_out + st->preemph * st->memE;
	   /* This is an arbitrary test for saturation in the microphone signal */
	   if (in[i] <= -32000 || in[i] >= 32000)
	   {
		   if (st->saturated == 0)
			   st->saturated = 1;
	   }
	   out[i] = WORD2INT(tmp_out);
	   st->memE = tmp_out;
   }

   /* Compute error signal (filter update version) */ 
   for (i=0;i<st->frame_size;i++)
   {
	   st->e[i+st->frame_size] = st->e[i];
	   st->e[i] = 0;
   }

   /* Compute a bunch of correlations */
   Sey += mdf_inner_prod(st->e+st->frame_size, st->y+st->frame_size, st->frame_size);
   Syy += mdf_inner_prod(st->y+st->frame_size, st->y+st->frame_size, st->frame_size);
   Sdd += mdf_inner_prod(st->input, st->input, st->frame_size);

   /* Convert error to frequency domain */
   spx_fft(st->fft_table, st->e, st->E);
   for (i=0;i<st->frame_size;i++)
	   st->y[i] = 0;
   spx_fft(st->fft_table, st->y, st->Y);

   /* Compute power spectrum of echo (X), error (E) and filter response (Y) */
   power_spectrum_accum(st->E, st->Rf, N);
   power_spectrum_accum(st->Y, st->Yf, N);


   /* Do some sanity check */
   if (!(Syy>=0 && Sxx>=0 && See >= 0) || !(Sff < N*1e9 && Syy < N*1e9 && Sxx < N*1e9))
   {
	   /* Things have gone really bad */
	   st->screwed_up += 50;
	   for (i=0;i<st->frame_size;i++)
		   out[i] = 0;
   } else if (Sff > Sdd + (float)N * (float)10000)
   {
	   /* AEC seems to add lots of echo instead of removing it, let's see if it will improve */
	   st->screwed_up++;
   } else {
	   /* Everything's fine */
	   st->screwed_up=0;
   }
   if (st->screwed_up>=50)
   {
	   fprintf(stderr,"warning:  The echo canceller started acting funny and got slapped (reset). It swears it will behave now.\n");
	   speex_echo_state_reset(st);
	   return;
   }

   /* Add a small noise floor to make sure not to have problems when dividing */
   See = max(See, (float)N * (float)100);

   Sxx += mdf_inner_prod(st->x+st->frame_size, st->x+st->frame_size, st->frame_size);
   power_spectrum_accum(st->X, st->Xf, N);

   /* Smooth far end energy estimate over time */
   for (j=0;j<=st->frame_size;j++)
	   st->power[j] = ss_1 * st->power[j] + 1 + ss * st->Xf[j];

   /* Compute filtered spectra and (cross-)correlations */
   for (j=st->frame_size;j>=0;j--)
   {
      float Eh, Yh;
      Eh = st->Rf[j] - st->Eh[j];
      Yh = st->Yf[j] - st->Yh[j];
      Pey = Pey + Eh*Yh;
      Pyy = Pyy + Yh*Yh;

      st->Eh[j] = (1-st->spec_average)*st->Eh[j] + st->spec_average*st->Rf[j];
      st->Yh[j] = (1-st->spec_average)*st->Yh[j] + st->spec_average*st->Yf[j];
   }
   
   Pyy = sqrt(Pyy);
   Pey = Pey / Pyy;

   /* Compute correlation updatete rate */
   tmp32 = st->beta0 * Syy;
   if (tmp32 > st->beta_max * See)
      tmp32 = st->beta_max * See;
   alpha = tmp32 / See;
   alpha_1 = 1.f - alpha;
   /* Update correlations (recursive average) */
   st->Pey = alpha_1 * st->Pey + alpha * Pey;
   st->Pyy = alpha_1 * st->Pyy + alpha * Pyy;
   if (st->Pyy < 1.f)
      st->Pyy = 1.f;
   if (st->Pey < MIN_LEAK * st->Pyy)
      st->Pey = MIN_LEAK * st->Pyy;
   if (st->Pey > st->Pyy)
      st->Pey = st->Pyy;
   /* leak_estimate is the linear regression result */
   st->leak_estimate = st->Pey / st->Pyy;
   if (st->leak_estimate > 16383)
      st->leak_estimate = 32767;
   else
      st->leak_estimate = st->leak_estimate;
   
   /* Compute Residual to Error Ratio */
   RER = (.0001*Sxx + 3.*st->leak_estimate * Syy) / See;
   /* Check for y in e (lower bound on RER) */
   if (RER < Sey*Sey/(1+See*Syy))
      RER = Sey*Sey/(1+See*Syy);
   if (RER > .5)
      RER = .5;


   if (!st->adapted && st->sum_adapt > M && st->leak_estimate * Syy > .03f * Syy)
   {
      st->adapted = 1;
   }

   if (st->adapted)
   {
      for (i=0;i<=st->frame_size;i++)
      {
         float r, e;
         /* Compute frequency-domain adaptation mask */
         r = st->leak_estimate * st->Yf[i];
         e = st->Rf[i]+1;

         if (r>.5*e)
            r = .5*e;

         r = .7 * r + .3 * (float)(RER * e);
         st->power_1[i] = r / (e*(st->power[i]+10));
      }
   } else {
      /* Temporary adaption rate if filter is not yet adapted enough */
      float adapt_rate=0;

      if (Sxx > (float)N * (float)1000) 
      {
         tmp32 = .25f * Sxx;

         if (tmp32 > .25*See)
            tmp32 = .25*See;

         adapt_rate = tmp32 / See;
      }
      for (i=0;i<=st->frame_size;i++)
         st->power_1[i] = adapt_rate / (st->power[i] + 10);

	  st->sum_adapt = st->sum_adapt + adapt_rate;
   }

   for (i=0;i<st->frame_size;i++)
	   st->last_y[i] = st->last_y[st->frame_size+i];
   if (st->adapted)
	   for (i=0;i<st->frame_size;i++)
		   st->last_y[st->frame_size+i] = in[i]-out[i];
}

/* Compute spectrum of estimated echo for use in an echo post-filter */
void speex_echo_get_residual(SpeexEchoState *st, float *residual_echo, int len)
{
	int i;
	float leak2;
	int N;

	N = st->window_size;

	/* Apply hanning window (should pre-compute it)*/
	for (i=0;i<N;i++)
		st->y[i] = st->window[i] * st->last_y[i];

	/* Compute power spectrum of the echo */
   spx_fft(st->fft_table, st->y, st->Y);
   power_spectrum(st->Y, residual_echo, N);
      

   if (st->leak_estimate>.5)
      leak2 = 1;
   else
      leak2 = 2*st->leak_estimate;

   /* Estimate residual echo */
   for (i=0;i<=st->frame_size;i++)
      residual_echo[i] = (__int32)(leak2 * residual_echo[i]);
   
}
