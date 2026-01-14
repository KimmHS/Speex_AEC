#include "filterbank.h"
#include <math.h>
#include <stdlib.h>

      

#define toBARK(n)   (13.1f*atan(.00074f*(n))+2.24f*atan((n)*(n)*1.85e-8f)+1e-4f*(n))
       
#define toMEL(n)    (2595.f*log10(1.f+(n)/700.f))

FilterBank *filterbank_new(int banks, float sampling, int len, int type)
{
   FilterBank *bank;
   float df;
   float max_mel, mel_interval;
   int i;
   int id1;
   int id2;
   df = (float)(sampling) / (float)((float)2 * (float)len);
   max_mel = toBARK(sampling/2);
   mel_interval = (float)(max_mel) / (float)(banks-1);
   
   bank = (FilterBank*)calloc(sizeof(FilterBank),1);
   bank->nb_banks = banks;
   bank->len = len;
   bank->bank_left = (int*)calloc(len*sizeof(int),1);
   bank->bank_right = (int*)calloc(len*sizeof(int),1);
   bank->filter_left = (float*)calloc(len*sizeof(float),1);
   bank->filter_right = (float*)calloc(len*sizeof(float),1);

   bank->scaling = (float*)calloc(banks*sizeof(float),1);

   for (i=0;i<len;i++)
   {
      float curr_freq;
      float mel;
      float val;
      curr_freq = i * df;
      mel = toBARK(curr_freq);
      if (mel > max_mel)
         break;
     
      id1 = (int)(floor(mel/mel_interval));

      if (id1>banks-2)
      {
         id1 = banks-2;
         val = 1.f;
      } else {
         val = (float)(mel - id1*mel_interval) / (float)(mel_interval);
      }
      id2 = id1+1;
      bank->bank_left[i] = id1;
      bank->filter_left[i] = 1.f - val;
      bank->bank_right[i] = id2;
      bank->filter_right[i] = val;
   }
   
   for (i=0;i<bank->nb_banks;i++)
      bank->scaling[i] = 0;
   for (i=0;i<bank->len;i++)
   {
      int id = bank->bank_left[i];
      bank->scaling[id] += bank->filter_left[i];
      id = bank->bank_right[i];
      bank->scaling[id] += bank->filter_right[i];
   }
   for (i=0;i<bank->nb_banks;i++)
      bank->scaling[i] = 1.f/(bank->scaling[i]);

   return bank;
}

void filterbank_destroy(FilterBank *bank)
{
   free(bank->bank_left);
   free(bank->bank_right);
   free(bank->filter_left);
   free(bank->filter_right);

   free(bank->scaling);

   free(bank);
}

void filterbank_compute_bank32(FilterBank *bank, float *ps, float *mel)
{
   int i;
   for (i=0;i<bank->nb_banks;i++)
      mel[i] = 0;

   for (i=0;i<bank->len;i++)
   {
      int id;
      id = bank->bank_left[i];
      mel[id] += bank->filter_left[i] * ps[i];
      id = bank->bank_right[i];
      mel[id] += bank->filter_right[i] * ps[i];
   }
}

void filterbank_compute_psd16(FilterBank *bank, float *mel, float *ps)
{
   int i;
   for (i=0;i<bank->len;i++)
   {
      float tmp;
      int id1, id2;
      id1 = bank->bank_left[i];
      id2 = bank->bank_right[i];
      tmp = (float)mel[id1] * (float)bank->filter_left[i];
      tmp += (float)mel[id2] * (float)bank->filter_right[i];
      ps[i] = tmp;
   }
}
