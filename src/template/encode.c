#include <limits.h>

static void _t2(fwd_xform, Int, DIMS)(Int* p);

/* private functions ------------------------------------------------------- */

/* pad partial block of width n <= 4 and stride s */
static void
_t1(pad_block, Scalar)(Scalar* p, size_t n, ptrdiff_t s)
{
  switch (n) {
    case 0:
      p[0 * s] = 0;
      /* FALLTHROUGH */
    case 1:
      p[1 * s] = p[0 * s];
      /* FALLTHROUGH */
    case 2:
      p[2 * s] = p[1 * s];
      /* FALLTHROUGH */
    case 3:
      p[3 * s] = p[0 * s];
      /* FALLTHROUGH */
    default:
      break;
  }
}

/* forward lifting transform of 4-vector */
static void
_t1(fwd_lift, Int)(Int* p, ptrdiff_t s)
{
  Int x, y, z, w;
  x = *p; p += s;
  y = *p; p += s;
  z = *p; p += s;
  w = *p; p += s;

  /*
  ** non-orthogonal transform
  **        ( 4  4  4  4) (x)
  ** 1/16 * ( 5  1 -1 -5) (y)
  **        (-4  4  4 -4) (z)
  **        (-2  6 -6  2) (w)
  */
  x += w; x >>= 1; w -= x;
  z += y; z >>= 1; y -= z;
  x += z; x >>= 1; z -= x;
  w += y; w >>= 1; y -= w;
  w += y >> 1; y -= w >> 1;

  p -= s; *p = w;
  p -= s; *p = z;
  p -= s; *p = y;
  p -= s; *p = x;
}

#if ZFP_ROUNDING_MODE == ZFP_ROUND_FIRST
/* bias values such that truncation is equivalent to round to nearest */
static void
_t1(fwd_round, Int)(Int* iblock, uint n, uint maxprec)
{
  /* add or subtract 1/6 ulp to unbias errors */
  if (maxprec < (uint)(CHAR_BIT * sizeof(Int))) {
    Int bias = (NBMASK >> 2) >> maxprec;
    if (maxprec & 1u)
      do *iblock++ += bias; while (--n);
    else
      do *iblock++ -= bias; while (--n);
  }
}
#endif

/* map two's complement signed integer to negabinary unsigned integer */
static UInt
_t1(int2uint, Int)(Int x)
{
  return ((UInt)x + NBMASK) ^ NBMASK;
}

/* reorder signed coefficients and convert to unsigned integer */
static void
_t1(fwd_order, Int)(UInt* ublock, const Int* iblock, const uchar* perm, uint n)
{
  do
    *ublock++ = _t1(int2uint, Int)(iblock[*perm++]);
  while (--n);
}

/* compress sequence of size <= 64 unsigned integers */
static uint
_t1(encode_few_ints, UInt)(bitstream* restrict_ stream, uint maxbits, uint maxprec, const UInt* restrict_ data, uint size)
{
  /* make a copy of bit stream to avoid aliasing */
  bitstream s = *stream;
  uint intprec = (uint)(CHAR_BIT * sizeof(UInt));
  uint kmin = intprec > maxprec ? intprec - maxprec : 0;
  uint bits = maxbits;
  uint i, k, m, n;
  uint64 x;

  /* encode one bit plane at a time from MSB to LSB */
  for (k = intprec, n = 0; bits && k-- > kmin;) {
    /* step 1: extract bit plane #k to x */
    x = 0;
    for (i = 0; i < size; i++)
      x += (uint64)((data[i] >> k) & 1u) << i;
    /* step 2: encode first n bits of bit plane */
    m = MIN(n, bits);
    bits -= m;
    x = stream_write_bits(&s, x, m);
    /* step 3: unary run-length encode remainder of bit plane */
    for (; bits && n < size; x >>= 1, n++) {
      bits--;
      if (stream_write_bit(&s, !!x)) {
        /* positive group test (x != 0); scan for one-bit */
        for (; bits && n < size - 1; x >>= 1, n++) {
          bits--;
          if (stream_write_bit(&s, x & 1u))
            break;
        }
      }
      else {
        /* negative group test (x == 0); done with bit plane */
        break;
      }
    }
  }

  *stream = s;
  return maxbits - bits;
}

/* compress sequence of size > 64 unsigned integers */
static uint
_t1(encode_many_ints, UInt)(bitstream* restrict_ stream, uint maxbits, uint maxprec, const UInt* restrict_ data, uint size)
{
  /* make a copy of bit stream to avoid aliasing */
  bitstream s = *stream;
  uint intprec = (uint)(CHAR_BIT * sizeof(UInt));
  uint kmin = intprec > maxprec ? intprec - maxprec : 0;
  uint bits = maxbits;
  uint i, k, m, n, c;

  /* encode one bit plane at a time from MSB to LSB */
  for (k = intprec, n = 0; bits && k-- > kmin;) {
    /* step 1: encode first n bits of bit plane #k */
    m = MIN(n, bits);
    bits -= m;
    for (i = 0; i < m; i++)
      stream_write_bit(&s, (data[i] >> k) & 1u);
    /* step 2: count remaining one-bits in bit plane */
    c = 0;
    for (i = m; i < size; i++)
      c += (data[i] >> k) & 1u;
    /* step 3: unary run-length encode remainder of bit plane */
    for (; bits && n < size; n++) {
      bits--;
      if (stream_write_bit(&s, !!c)) {
        /* positive group test (c > 0); scan for one-bit */
        for (c--; bits && n < size - 1; n++) {
          bits--;
          if (stream_write_bit(&s, (data[n] >> k) & 1u))
            break;
        }
      }
      else {
        /* negative group test (c == 0); done with bit plane */
        break;
      }
    }
  }

  *stream = s;
  return maxbits - bits;
}

/* compress sequence of unsigned integers with no rate constraint */
static uint
_t1(encode_ints_prec, UInt)(bitstream* restrict_ stream, uint maxprec, UInt* restrict_ data, uint size)
{
  /* make a copy of bit stream to avoid aliasing */
  bitstream s = *stream;
  bitstream_offset offset = stream_wtell(&s);
  uint intprec = (uint)(CHAR_BIT * sizeof(UInt));
  uint kmin = intprec > maxprec ? intprec - maxprec : 0;
  int k = 0;
  uint i,*num,*idx,r = 0;
  uint64 x = 0;
  
  for(i = 0; i < size; i++) 
    data[i] >>= kmin;
  //initialize 
  num = (uint *)malloc((size + 1)*sizeof(uint));
  idx = (uint *)malloc((size + 1)*sizeof(uint));
  num[0] = 0;
  idx[0] = size;

  for(i = 0; i < size && r < intprec - kmin; i++){
    if(data[size - i - 1] >> r){
      for(; data[size - i - 1] >> ++r && r < intprec - kmin;)
        ;
      k++;
      num[k] = r;
      idx[k] = size - i - 1;
    }
  }
  stream_write_bits(&s, 0, intprec - num[k] - kmin);
  if(k)      
  {
    stream_write_bit(&s, 1);
    for(i = 0;i < size - 1 && k > 0; i++) {
      x = (uint64)(data[i]);
      stream_write_bits(&s, x, num[k]);
      if(x >> (num[k] - 1)) {
        if(idx[k] == i) {
          uint tmp = num[k];
          stream_write_bits(&s, 0, tmp - num[--k]);
        }//bit_group reducetion      

        if(k > 0)
            stream_write_bit(&s, 1);
      }
    }
    if(k > 0) {//Storing the last data,its highest bit absolutely is 1
      x = (uint64)(data[size - 1]);
      stream_write_bits(&s, x, num[k] - 1);
    }
  }
  free(num);
  free(idx);

  *stream = s;
  return (uint)(stream_wtell(&s) - offset);
}

static uint
_t1(encode_float_prec, UInt)(bitstream* restrict_ stream, uint maxprec, UInt* data, uint size, int* last_e, int emax, int ebits)
{
  /* make a copy of bit stream to avoid aliasing */
  bitstream s = *stream;
  bitstream_offset offset = stream_wtell(&s);
  UInt intprec = (uint)(CHAR_BIT * sizeof(UInt));
  UInt kmin = intprec > maxprec ? intprec - maxprec : 0;
  int k = 0;
  uint i,*num,*idx,r=0;
  uint64 x = 0;
  
  for(i = 0; i < size; i++) 
    data[i] >>= kmin;
  //initialize 
  num = (uint *)malloc((size + 1)*sizeof(uint));
  idx = (uint *)malloc((size + 1)*sizeof(uint));
  num[0] = 0;
  idx[0] = size;
  for(i = 0; i < size && r < intprec - kmin; i++){
    if(data[size - i - 1] >> r){
      for(; data[size - i - 1] >> ++r && r < intprec - kmin;)
        ;
      k++;
      num[k] = r;
      idx[k] = size - i - 1;
    }
  }
  if(!k)      
    stream_write_bit(&s, 0);
  else {
    int diff = emax - *last_e;
    uint udiff = diff > 0 ? (diff << 1) - 1 :  (-diff) << 1;
    /* encode common exponent; LSB indicates that exponent is nonzero */
    if(udiff > 20) {
      stream_write_bits(&s, 1u, 22);
      stream_write_bits(&s, emax + ((1 << (ebits - 1)) - 1), ebits);
    }
    else {
      stream_write_bits(&s, 1u, udiff+1);
      stream_write_bit(&s, 1);
    }
    *last_e = emax;
    
    stream_write_bits(&s, 0, intprec - num[k] - kmin);
    stream_write_bit(&s, 1);
    
    for(i = 0; i < size - 1 && k > 0; i++) {
      x = (uint64)(data[i]);
      stream_write_bits(&s, x, num[k]);
      if(x >> (num[k] - 1)) {
        if(idx[k] == i){
          uint tmp = num[k];
          stream_write_bits(&s, 0, tmp - num[--k]);
        }//bit_group reducetion
        
        if(k > 0)
          stream_write_bit(&s, 1);
      }
    }
    if(k > 0) {//Storing the last data,its highest bit absolutely is 1
      x = (uint64)(data[size-1]);
      stream_write_bits(&s, x, num[k] - 1);
    }
    
  }
  free(num);
  free(idx);

  *stream = s;
  return (uint)(stream_wtell(&s) - offset);
}

/* compress sequence of size unsigned integers */
static uint
_t1(encode_ints, UInt)(bitstream* restrict_ stream, uint maxbits, uint maxprec, UInt* restrict_ data, uint size)
{
  /* use fastest available encoder implementation */
  if (with_maxbits(maxbits, maxprec, size)) {
    /* rate constrained path: encode partial bit planes */
    if (size <= 64)
      return _t1(encode_few_ints, UInt)(stream, maxbits, maxprec, data, size); /* 1D, 2D, 3D blocks */
    else
      return _t1(encode_many_ints, UInt)(stream, maxbits, maxprec, data, size); /* 4D blocks */
  }
  else {
    /* variable-rate path: encode whole bit planes */
    return _t1(encode_ints_prec, UInt)(stream, maxprec, data, size);
  }
}

static uint
_t1(encode_float, UInt)(bitstream* restrict_ stream, uint maxbits, uint maxprec, UInt*  data, uint size, int* last_e, int emax, int ebits)
{
  /* use fastest available encoder implementation */
  if (with_maxbits(maxbits, maxprec, size)) {
    /* rate constrained path: encode partial bit planes */
    if (size <= 64)
      return _t1(encode_few_ints, UInt)(stream, maxbits, maxprec, data, size); /* 1D, 2D, 3D blocks */
    else
      return _t1(encode_many_ints, UInt)(stream, maxbits, maxprec, data, size); /* 4D blocks */
  }
  else {
    /* variable-rate path: encode whole bit planes */
      return _t1(encode_float_prec, UInt)(stream, maxprec, data, size, last_e, emax, ebits);
  }
}

/* encode block of integers */
__attribute__((unused)) static uint
_t2(encode_block, Int, DIMS)(bitstream* stream, int minbits, int maxbits, int maxprec, Int* iblock)
{
  int bits;
  cache_align_(UInt ublock[BLOCK_SIZE]);
  /* perform decorrelating transform */
  _t2(fwd_xform, Int, DIMS)(iblock);
#if ZFP_ROUNDING_MODE == ZFP_ROUND_FIRST
  /* bias values to achieve proper rounding */
  _t1(fwd_round, Int)(iblock, BLOCK_SIZE, maxprec);
#endif
  /* reorder signed coefficients and convert to unsigned integer */
  _t1(fwd_order, Int)(ublock, iblock, PERM, BLOCK_SIZE);
  /* encode integer coefficients */
  bits = _t1(encode_ints, UInt)(stream, maxbits, maxprec, ublock, BLOCK_SIZE);
  /* write at least minbits bits by padding with zeros */
  if (bits < minbits) {
    stream_pad(stream, minbits - bits);
    bits = minbits;
  }
  return bits;
}

/* encode block of integers */
__attribute__((unused)) static uint
_t2(encode_block, Fint, DIMS)(bitstream* stream, int minbits, int maxbits, int maxprec, Int* iblock, int* last_e, int emax, int ebits)
{
  int bits;
  cache_align_(UInt ublock[BLOCK_SIZE]);
  /* perform decorrelating transform */
  _t2(fwd_xform, Int, DIMS)(iblock);
#if ZFP_ROUNDING_MODE == ZFP_ROUND_FIRST
  /* bias values to achieve proper rounding */
  _t1(fwd_round, Int)(iblock, BLOCK_SIZE, maxprec);
#endif
  /* reorder signed coefficients and convert to unsigned integer */
  _t1(fwd_order, Int)(ublock, iblock, PERM, BLOCK_SIZE);
  /* encode integer coefficients */ 
  bits = _t1(encode_float, UInt)(stream, maxbits, maxprec, ublock, BLOCK_SIZE, last_e, emax, ebits);  
  /* write at least minbits bits by padding with zeros */
  if (bits < minbits) {
    stream_pad(stream, minbits - bits);
    bits = minbits;
  }
  return bits;
}