
#include <math.h>
#include "preprocess.h"
#include "echo.h"
#include "smallft.h"
#include "filterbank.h"
#include <stdio.h>
#include <stdlib.h>


#define min(a,b) ((a) < (b) ? (a) : (b))
#define max(a,b) ((a) > (b) ? (a) : (b))
#define M_PI           3.14159265358979323846
#define spx_cos_norm(x) (cos((.5f*M_PI)*(x)))
#define qcurve(x) 1.f/(1.f+.15f/(SNR_SCALING*x));

#define LOUDNESS_EXP 5.f
#define AMP_SCALE .001f
#define AMP_SCALE_1 1000.f
      
#define NB_BANDS 24

#define SPEECH_PROB_START_DEFAULT       0.35f
#define SPEECH_PROB_CONTINUE_DEFAULT    0.20f
#define NOISE_SUPPRESS_DEFAULT       -15
#define ECHO_SUPPRESS_DEFAULT        -40
#define ECHO_SUPPRESS_ACTIVE_DEFAULT -15

#define SNR_SCALING 1.f
#define FRAC_SCALING 1.f
#define EXPIN_SCALING 1.f

/** Speex pre-processor state. */
struct SpeexPreprocessState_ {
   /* Basic info */
   int    frame_size;        /**< Number of samples processed each time */
   int    ps_size;           /**< Number of points in the power spectrum */
   int    sampling_rate;     /**< Sampling rate of the input/output */
   int    nbands;
   FilterBank *bank;
   
   /* Parameters */
   int    noise_suppress;
   int    echo_suppress;
   int    echo_suppress_active;
   SpeexEchoState *echo_state;
   
   float	speech_prob;  /**< Probability last frame was speech */

   /* DSP-related arrays */
   float *frame;      /**< Processing frame (2*ps_size) */
   float *ft;         /**< Processing frame in freq domain (2*ps_size) */
   float *ps;         /**< Current power spectrum */
   float *gain2;      /**< Adjusted gains */
   float *gain_floor; /**< Minimum gain allowed */
   float *window;     /**< Analysis/Synthesis window */
   float *noise;      /**< Noise estimate */
   float *old_ps;     /**< Power spectrum for last frame */
   float *gain;       /**< Ephraim Malah gain */
   float *prior;      /**< A-priori SNR */
   float *post;       /**< A-posteriori SNR */

   float *S;          /**< Smoothed power spectrum */
   float *Smin;       /**< See Cohen paper */
   float *Stmp;       /**< See Cohen paper */
   int *update_prob;         /**< Probability of speech presence for noise update */

   float *zeta;       /**< Smoothed a priori SNR */
   float *echo_noise;
   float *residual_echo;

   /* Misc */
   float *inbuf;      /**< Input buffer (overlapped analysis) */
   float *outbuf;     /**< Output buffer (for overlap and add) */

   int    nb_adapt;          /**< Number of frames used for adaptation so far */
   int    min_count;         /**< Number of frames processed so far */
   void  *fft_lookup;        /**< Lookup table for the FFT */
};


static void conj_window(float *w, int len)
{
   int i;
   for (i=0;i<len;i++)
   {
      float tmp;
    
      float x = (float)((float)(4.f)*(float)(i)) /(float)(len);

      int inv=0;
      if (x<1.f)
      {
      } else if (x<2.f)
      {
         x=2.f-x;
         inv=1;
      } else if (x<3.f)
      {
         x=x-2.f;
         inv=1;
      } else {
         x=2.f-x+2.f; /* 4 - x */
      }
      x = 1.271903f * x;
      tmp = (.5f - .5f * spx_cos_norm(x))*(.5f - .5f * spx_cos_norm(x));
      if (inv)
         tmp=1.f - tmp;
      w[i]=sqrt(tmp);
   }
}

      

static __inline float hypergeom_gain(float xx)
{
   int ind;
   float integer, frac;
   float x;
   static const float table[21] = {
      0.82157f, 1.02017f, 1.20461f, 1.37534f, 1.53363f, 1.68092f, 1.81865f,
      1.94811f, 2.07038f, 2.18638f, 2.29688f, 2.40255f, 2.50391f, 2.60144f,
      2.69551f, 2.78647f, 2.87458f, 2.96015f, 3.04333f, 3.12431f, 3.20326f};
      x = EXPIN_SCALING*xx;
      integer = floor(2*x);
      ind = (int)integer;
      if (ind<0)
         return FRAC_SCALING;
      if (ind>19)
         return FRAC_SCALING*(1+.1296/x);
      frac = 2*x-integer;
      return FRAC_SCALING*((1-frac)*table[ind] + frac*table[ind+1])/sqrt(x+.0001f);
}

static void compute_gain_floor(int noise_suppress, int effective_echo_suppress, float *noise, float *echo, float *gain_floor, int len)
{
   int i;
   float echo_floor;
   float noise_floor;

   noise_floor = exp(.2302585f*noise_suppress);
   echo_floor = exp(.2302585f*effective_echo_suppress);

   /* Compute the gain floor based on different floors for the background noise and residual echo */
   for (i=0;i<len;i++)
      gain_floor[i] = FRAC_SCALING*sqrt(noise_floor*noise[i] + echo_floor*echo[i])/sqrt(1+noise[i] + echo[i]);
}

SpeexPreprocessState *speex_preprocess_state_init(int frame_size, int sampling_rate, void *ptr)
{
   int i;
   int N, N3, N4, M;

   SpeexPreprocessState *st = (SpeexPreprocessState *)calloc(sizeof(SpeexPreprocessState),1);
   st->frame_size = frame_size;
    
   /* Round ps_size down to the nearest power of two */
   st->ps_size = st->frame_size;

   N = st->ps_size;
   N3 = 2*N - st->frame_size;
   N4 = st->frame_size - N3;
   
   st->sampling_rate = sampling_rate;
   st->noise_suppress = NOISE_SUPPRESS_DEFAULT;
   st->echo_suppress = ECHO_SUPPRESS_DEFAULT;
   st->echo_suppress_active = ECHO_SUPPRESS_ACTIVE_DEFAULT;

   st->echo_state = (SpeexEchoState*) ptr;
   
   st->nbands = NB_BANDS;
   M = st->nbands;
   st->bank = filterbank_new(M, sampling_rate, N, 1);
   
   st->frame = (float*)calloc(2*N*sizeof(float),1);
   st->window = (float*)calloc(2*N*sizeof(float),1);
   st->ft = (float*)calloc(2*N*sizeof(float),1);
   
   st->ps = (float*)calloc((N+M)*sizeof(float),1);
   st->noise = (float*)calloc((N+M)*sizeof(float),1);
   st->echo_noise = (float*)calloc((N+M)*sizeof(float),1);
   st->residual_echo = (float*)calloc((N+M)*sizeof(float),1);
   st->old_ps = (float*)calloc((N+M)*sizeof(float),1);
   st->prior = (float*)calloc((N+M)*sizeof(float),1);
   st->post = (float*)calloc((N+M)*sizeof(float),1);
   st->gain = (float*)calloc((N+M)*sizeof(float),1);
   st->gain2 = (float*)calloc((N+M)*sizeof(float),1);
   st->gain_floor = (float*)calloc((N+M)*sizeof(float),1);
   st->zeta = (float*)calloc((N+M)*sizeof(float),1);
   
   st->S = (float*)calloc(N*sizeof(float),1);
   st->Smin = (float*)calloc(N*sizeof(float),1);
   st->Stmp = (float*)calloc(N*sizeof(float),1);
   st->update_prob = (int*)calloc(N*sizeof(int),1);
   
   st->inbuf = (float*)calloc(N3*sizeof(float),1);
   st->outbuf = (float*)calloc(N3*sizeof(float),1);

   conj_window(st->window, 2*N3);
   for (i=2*N3;i<2*st->ps_size;i++)
      st->window[i]=1.f;
   
   if (N4>0)
   {
      for (i=N3-1;i>=0;i--)
      {
         st->window[i+N3+N4]=st->window[i+N3];
         st->window[i+N3]=1;
      }
   }
   for (i=0;i<N+M;i++)
   {
      st->noise[i]=1.f;
      st->old_ps[i]=1;
      st->gain[i]=1.f;
      st->post[i]=1;
      st->prior[i]=1;
   }

   for (i=0;i<N;i++)
      st->update_prob[i] = 1;
   for (i=0;i<N3;i++)
   {
      st->inbuf[i]=0;
      st->outbuf[i]=0;
   }

   st->fft_lookup = spx_fft_init(2*N);

   st->nb_adapt=0;
   st->min_count=0;
   return st;
}

void speex_preprocess_state_destroy(SpeexPreprocessState *st)
{
   free(st->frame);
   free(st->ft);
   free(st->ps);
   free(st->gain2);
   free(st->gain_floor);
   free(st->window);
   free(st->noise);
   free(st->old_ps);
   free(st->gain);
   free(st->prior);
   free(st->post);

   free(st->echo_noise);
   free(st->residual_echo);

   free(st->S);
   free(st->Smin);
   free(st->Stmp);
   free(st->update_prob);
   free(st->zeta);

   free(st->inbuf);
   free(st->outbuf);

   spx_fft_destroy(st->fft_lookup);
   filterbank_destroy(st->bank);
   free(st);
}


static void preprocess_analysis(SpeexPreprocessState *st, __int16 *x)
{
   int i;
   int N = st->ps_size;
   int N3 = 2*N - st->frame_size;
   int N4 = st->frame_size - N3;
   float *ps=st->ps;

   /* 'Build' input frame */
   for (i=0;i<N3;i++)
      st->frame[i]=st->inbuf[i];
   for (i=0;i<st->frame_size;i++)
      st->frame[N3+i]=x[i];
   
   /* Update inbuf */
   for (i=0;i<N3;i++)
      st->inbuf[i]=x[N4+i];

   /* Windowing */
   for (i=0;i<2*N;i++)
      st->frame[i] = st->frame[i] * st->window[i];
   
   /* Perform FFT */
   spx_fft(st->fft_lookup, st->frame, st->ft);
         
   /* Power spectrum */
   ps[0]=(float)(st->ft[0])*(float)(st->ft[0]);
   for (i=1;i<N;i++)
      ps[i]=(float)(st->ft[2*i-1])*(float)(st->ft[2*i-1]) + (float)(st->ft[2*i])*(float)(st->ft[2*i]);
   for (i=0;i<N;i++)
      st->ps[i] = st->ps[i];

   filterbank_compute_bank32(st->bank, ps, ps+N);
}

static void update_noise_prob(SpeexPreprocessState *st)
{
   int i;
   int min_range;
   int N = st->ps_size;

   for (i=1;i<N-1;i++)
      st->S[i] =  .8f * st->S[i] + .05f * st->ps[i-1] 
                      + .1f * st->ps[i] + .05f * st->ps[i+1];
   st->S[0] =  .8f * st->S[0] + .2f * st->ps[0];
   st->S[N-1] =  .8f * st->S[N-1] + .2f * st->ps[N-1];
   
   if (st->nb_adapt==1)
   {
      for (i=0;i<N;i++)
         st->Smin[i] = st->Stmp[i] = 0;
   }

   if (st->nb_adapt < 100)
      min_range = 15;
   else if (st->nb_adapt < 1000)
      min_range = 50;
   else if (st->nb_adapt < 10000)
      min_range = 150;
   else
      min_range = 300;
   if (st->min_count > min_range)
   {
      st->min_count = 0;
      for (i=0;i<N;i++)
      {
         st->Smin[i] = min(st->Stmp[i], st->S[i]);
         st->Stmp[i] = st->S[i];
      }
   } else {
      for (i=0;i<N;i++)
      {
         st->Smin[i] = min(st->Smin[i], st->S[i]);
         st->Stmp[i] = min(st->Stmp[i], st->S[i]);      
      }
   }
   for (i=0;i<N;i++)
   {
      if (.4f * st->S[i] > st->Smin[i])
         st->update_prob[i] = 1;
      else
         st->update_prob[i] = 0;
   
   }

}

void speex_echo_get_residual(SpeexEchoState *st, float *Yout, int len);


int speex_preprocess_run(SpeexPreprocessState *st, __int16 *x)
{
   int i;
   int M;
   int N = st->ps_size;
   int N3 = 2*N - st->frame_size;
   int N4 = st->frame_size - N3;
   float *ps=st->ps;
   float Zframe;
   float Pframe;
   float beta, beta_1;
   float effective_echo_suppress;
   
   st->nb_adapt++;
   if (st->nb_adapt>20000)
      st->nb_adapt = 20000;
   st->min_count++;
   
   beta = max(.03,(float)(1.f) / (float)(st->nb_adapt));
   beta_1 = 1.f-beta;
   M = st->nbands;
   /* Deal with residual echo if provided */
   if (st->echo_state)
   {
      speex_echo_get_residual(st->echo_state, st->residual_echo, N);

      if (!(st->residual_echo[0] >=0 && st->residual_echo[0]<N*1e9f))
      {
         for (i=0;i<N;i++)
            st->residual_echo[i] = 0;
      }

      for (i=0;i<N;i++)
         st->echo_noise[i] = max(.6f * st->echo_noise[i], st->residual_echo[i]);
      filterbank_compute_bank32(st->bank, st->echo_noise, st->echo_noise+N);
   } else {
      for (i=0;i<N+M;i++)
         st->echo_noise[i] = 0;
   }
   preprocess_analysis(st, x);

   update_noise_prob(st);
   
   /* Update the noise estimate for the frequencies where it can be */
   for (i=0;i<N;i++)
   {
      if (!st->update_prob[i] || st->ps[i] < st->noise[i])
         st->noise[i] = max(0,(beta_1 * st->noise[i] + beta * st->ps[i]));
   }
   filterbank_compute_bank32(st->bank, st->noise, st->noise+N);

   /* Special case for first frame */
   if (st->nb_adapt==1)
      for (i=0;i<N+M;i++)
         st->old_ps[i] = ps[i];

   /* Compute a posteriori SNR */
   for (i=0;i<N+M;i++)
   {
      float gamma;
      
      /* Total noise estimate including residual echo and reverberation */
      float tot_noise = 1 + st->noise[i] + st->echo_noise[i];// + st->reverb_estimate[i];
      
      /* A posteriori SNR = ps/noise - 1*/
      st->post[i] = ps[i]/tot_noise - 1.f;
      st->post[i]=min(st->post[i], 100.f);
      
      /* Computing update gamma = .1 + .9*(old/(old+noise))^2 */
      gamma = .1f + .89f * (st->old_ps[i]/(st->old_ps[i] + tot_noise))*(st->old_ps[i]/(st->old_ps[i] + tot_noise));
      
      /* A priori SNR update = gamma*max(0,post) + (1-gamma)*old/noise */
      st->prior[i] = (float)gamma * (float)max(0,st->post[i]) + (float)(1.f-gamma) * (float)(st->old_ps[i]/tot_noise);
      st->prior[i]=min(st->prior[i], 100.f);
   }

   /* Recursive average of the a priori SNR. A bit smoothed for the psd components */
   st->zeta[0] = (float).7f * (float)st->zeta[0] + (float).3f * (float)st->prior[0];
   for (i=1;i<N-1;i++)
      st->zeta[i] = (float).7f * st->zeta[i] + (float).15f * (float)st->prior[i] +
                           (float).075f * (float)st->prior[i-1] + (float).075f * st->prior[i+1];
   for (i=N-1;i<N+M;i++)
      st->zeta[i] = (float).7f * (float)st->zeta[i] + (float).3f * (float)st->prior[i];

   /* Speech probability of presence for the entire frame is based on the average filterbank a priori SNR */
   Zframe = 0;
   for (i=N;i<N+M;i++)
      Zframe = Zframe + st->zeta[i];
   Pframe = .1f + .899f * qcurve((float)(Zframe) / (float)(st->nbands));
   
   effective_echo_suppress = (float)(1.f - Pframe) * (float)st->echo_suppress + (float)Pframe * (float)st->echo_suppress_active;
   
   compute_gain_floor(st->noise_suppress, effective_echo_suppress, st->noise+N, st->echo_noise+N, st->gain_floor+N, M);
         
   for (i=N;i<N+M;i++)
   {
      /* See EM and Cohen papers*/
      float theta;
      /* Gain from hypergeometric function */
      float MM;
      /* Weiner filter gain */
      float prior_ratio;
      /* a priority probability of speech presence based on Bark sub-band alone */
      float P1;
      /* Speech absence a priori probability (considering sub-band and frame) */
      float q;

      
      prior_ratio = (float)(st->prior[i]) / (float)(st->prior[i] + 1);
      theta = prior_ratio * (1.f+st->post[i]);

      MM = hypergeom_gain(theta);
      /* Gain with bound */
      st->gain[i] = min(1.f, prior_ratio * MM);
      /* Save old Bark power spectrum */
      st->old_ps[i] = .2f * st->old_ps[i] + .8f * (st->gain[i])*(st->gain[i]) * ps[i];

      P1 = .199f + .8f * qcurve (st->zeta[i]);
      q = 1.f - Pframe * P1;

      st->gain2[i]=1/(1.f + (q/(1.f-q))*(1+st->prior[i])*exp(-theta));

   }
   /* Convert the EM gains and speech prob to linear frequency */
   filterbank_compute_psd16(st->bank,st->gain2+N, st->gain2);
   filterbank_compute_psd16(st->bank,st->gain+N, st->gain);
   

   filterbank_compute_psd16(st->bank,st->gain_floor+N, st->gain_floor);

   /* Compute gain according to the Ephraim-Malah algorithm -- linear frequency */
   for (i=0;i<N;i++)
   {
	   float MM;
	   float theta;
	   float prior_ratio;
	   float tmp;
	   float p;
	   float g;

	   /* Wiener filter gain */
	   prior_ratio = (float)(st->prior[i]) / (float)(st->prior[i] + 1);
	   theta = prior_ratio * (1.f+st->post[i]);

	   /* Optimal estimator for loudness domain */
	   MM = hypergeom_gain(theta);
	   /* EM gain with bound */
	   g = min(1.f, prior_ratio * MM);
	   /* Interpolated speech probability of presence */
	   p = st->gain2[i];

	   /* Constrain the gain to be close to the Bark scale gain */
	   if (.333f*g > st->gain[i])
		   g = (float)3 * (float)st->gain[i];
	   st->gain[i] = g;

	   /* Save old power spectrum */
	   st->old_ps[i] = .2f * st->old_ps[i] + .8f * (st->gain[i])*(st->gain[i]) * ps[i];

	   /* Apply gain floor */
	   if (st->gain[i] < st->gain_floor[i])
		   st->gain[i] = st->gain_floor[i];

	   /* Take into account speech probability of presence (loudness domain MMSE estimator) */
	   /* gain2 = [p*sqrt(gain)+(1-p)*sqrt(gain _floor) ]^2 */
	   tmp = p * sqrt(st->gain[i]) + (1.f - p) * sqrt(st->gain_floor[i]);
	   st->gain2[i]=tmp*tmp;

   }


      
   /* Apply computed gain */
   for (i=1;i<N;i++)
   {
      st->ft[2*i-1] = st->gain2[i] * st->ft[2*i-1];
      st->ft[2*i] = st->gain2[i] * st->ft[2*i];
   }
   st->ft[0] = st->gain2[0] * st->ft[0];
   st->ft[2*N-1] = st->gain2[N-1] * st->ft[2*N-1];
   
   /* Inverse FFT with 1/N scaling */
   spx_ifft(st->fft_lookup, st->ft, st->frame);
   /* Scale back to original (lower) amplitude */
   for (i=0;i<2*N;i++)
      st->frame[i] = st->frame[i];
   
   /* Synthesis window (for WOLA) */
   for (i=0;i<2*N;i++)
      st->frame[i] = st->frame[i] * st->window[i];

   /* Perform overlap and add */
   for (i=0;i<N3;i++)
      x[i] = st->outbuf[i] + st->frame[i];
   for (i=0;i<N4;i++)
      x[N3+i] = st->frame[N3+i];
   
   /* Update outbuf */
   for (i=0;i<N3;i++)
      st->outbuf[i] = st->frame[st->frame_size+i];

   st->speech_prob = Pframe;
 
   
}


void speex_preprocess_estimate_update(SpeexPreprocessState *st, __int16 *x)
{
   int i;
   int N = st->ps_size;
   int N3 = 2*N - st->frame_size;
   int M;
   float *ps=st->ps;

   M = st->nbands;
   st->min_count++;
   
   preprocess_analysis(st, x);

   update_noise_prob(st);
   
   for (i=1;i<N-1;i++)
   {
      if (!st->update_prob[i] || st->ps[i] < st->noise[i])
      {
         st->noise[i] = .95f * st->noise[i] + .05f * st->ps[i];
      }
   }

   for (i=0;i<N3;i++)
      st->outbuf[i] = x[st->frame_size-N3+i] * st->window[st->frame_size+i];

   /* Save old power spectrum */
   for (i=0;i<N+M;i++)
      st->old_ps[i] = ps[i];

}
