/* SPDX-License-Identifier: GPL-2.0-or-later
 * Functional T805 floating point stack. Guest values retain their IEEE bits
 * and type. Host rounding/exception state is saved/restored per FP operation.
 * This is not a microcycle or diagnostic-microcode model. */
#include <math.h>
#include <float.h>
#include <fenv.h>
#if FLT_RADIX != 2 || FLT_MANT_DIG != 24 || DBL_MANT_DIG != 53 || FLT_MAX_EXP != 128 || DBL_MAX_EXP != 1024
#error "T805 FPU requires IEEE binary32/binary64 host arithmetic"
#endif
typedef char fp_size_check[(sizeof(float)==4 && sizeof(double)==8)?1:-1];

static fp_value fp_single(float x)
{
    uint32_t bits; memcpy(&bits,&x,4);
    return (fp_value){.bits=bits,.wide=0,.initialized=1};
}
static fp_value fp_double(double x)
{
    uint64_t bits; memcpy(&bits,&x,8);
    return (fp_value){.bits=bits,.wide=1,.initialized=1};
}
static float fp_s(fp_value v)
{
    float x; uint32_t bits=(uint32_t)v.bits; memcpy(&x,&bits,4); return x;
}
static double fp_d(fp_value v)
{
    if (!v.wide) return (double)fp_s(v);
    double x; memcpy(&x,&v.bits,8); return x;
}
static void fp_push(fp_value x)
{
    T.fp.r[2]=T.fp.r[1]; T.fp.r[1]=T.fp.r[0]; T.fp.r[0]=x;
}
static void fp_pop(void)
{
    T.fp.r[0]=T.fp.r[1]; T.fp.r[1]=T.fp.r[2];
}
static fp_value fp_read(uint32_t p,unsigned wide)
{
    uint64_t bits=rd32(p);
    if(wide) bits|=(uint64_t)rd32(p+4)<<32;
    return (fp_value){.bits=bits,.wide=wide,.initialized=1};
}
/* Diagnostic FPU state uses a 52-bit fraction, a split exponent, and
 * a separate sign/hidden-bit/precision/guard field. Keep the raw fields
 * alongside the IEEE functional representation, without passing arbitrary
 * diagnostic bit patterns through host floating point arithmetic. */
static fp_value fp_raw(uint64_t bits,uint32_t flags)
{
    fp_value v={0};
    v.rawvalid=v.initialized=1;
    v.rawflags=flags&0x801e007fu;
    v.rawbits=bits;
    v.wide=(flags&0x80000u)==0;
    uint64_t sig=bits&UINT64_C(0x000fffffffffffff);
    uint64_t exp=((bits>>52)&0x7feu)|((flags>>20)&1u);
    if(!(flags&8u) && exp==1) exp=0;
    v.bits=v.wide ? ((uint64_t)(flags&0x80000000u)<<32)|(exp<<52)|sig :
        (flags&0x80000000u)|((exp&255u)<<23)|(sig>>29);
    return v;
}
static fp_value fp_as_raw(fp_value v)
{
    if(v.rawvalid) return v;
    if(!v.initialized) return fp_raw(0,0);
    uint64_t sign=v.wide?v.bits>>63:(v.bits>>31)&1u;
    uint32_t exp=(uint32_t)(v.wide?(v.bits>>52)&2047u:(v.bits>>23)&255u);
    uint64_t frac=v.wide?v.bits&UINT64_C(0xfffffffffffff):(v.bits&0x7fffffu)<<29;
    uint32_t flags=(uint32_t)(sign<<31)|(v.wide?0:0x80000u)|((exp?exp:1)&1u ? 0x100000u:0)|(exp?8u:0);
    return fp_raw((uint64_t)((exp?exp:1)&~1u)<<52|frac,flags);
}
static void fp_store_test(uint32_t p,fp_value v)
{
    v=fp_as_raw(v);
    uint32_t f=v.rawflags;
    uint32_t hi=((uint32_t)(v.rawbits>>32)&0x7fefffffu)|(f&0x80000000u);
    if((f&0x100008u)==0x100008u) hi|=0x100000u;
    wr32(p,(uint32_t)v.rawbits);
    wr32(p+4,hi);
    wr32(p+8,f|((uint32_t)T.fp.diagnostic_round<<7)|(T.fp.diagnostic_mode?0x02000000u:0));
}
static fp_value fp_load_test(uint32_t p)
{
    return fp_raw(((uint64_t)(rd32(p+4)&0x7fffffffu)<<32)|rd32(p),rd32(p+8));
}
/* Raw diagnostic conversion: widen by rebiasing the split exponent,
 * retaining fraction bits beyond binary32 precision. */
static unsigned fp_raw_exp(fp_value v)
{
    return (unsigned)((v.rawbits>>52)&0x7feu)|((v.rawflags>>20)&1u)|((v.rawflags&0x60000u)>>6);
}
static uint64_t fp_raw_mantissa(fp_value v)
{
    return ((uint64_t)((v.rawflags>>3)&15u)<<55)|((v.rawbits&UINT64_C(0xfffffffffffff))<<3)|(v.rawflags&7u);
}
static fp_value fp_raw_pack(unsigned exp,uint64_t mant,uint32_t flags)
{
    exp&=0x1fffu;
    uint32_t f=(flags&0x80080000u)|((exp&1u)<<20)|((exp&0x1800u)<<6)
        |((uint32_t)(mant>>55)&15u)<<3|((uint32_t)mant&7u);
    return fp_raw(((uint64_t)(exp&0x7feu)<<52)|((mant>>3)&UINT64_C(0xfffffffffffff)),f);
}
static fp_value fp_raw_widen(fp_value v)
{
    uint64_t m=fp_raw_mantissa(v);
    unsigned exp=fp_raw_exp(v);
    if(!m) return fp_raw(0,(v.rawflags&0x80000000u)|0x100000u);
    unsigned original_exp=exp;
    while(!(m&UINT64_C(0x0080000000000000)) && m){
        m=(m<<1)&UINT64_C(0x07ffffffffffffff);exp--;
    }
    if(!m) exp=original_exp-63u; /* exhausted normalization counter */
    return fp_raw_pack(exp+896u,m,v.rawflags&0x80000000u);
}
/* Round the raw 56-bit diagnostic significand plus three guard bits to
 * the stored precision. Extended exponent/overflow cases are distinct
 * from ordinary host IEEE casts. */
static fp_value fp_raw_round(fp_value v)
{
    uint32_t flags=v.rawflags;
    unsigned exp=fp_raw_exp(v);
    uint64_t m=fp_raw_mantissa(v);
    bool single=(flags&0x80000u)!=0;
    if(!m) return fp_raw_pack(1,0,flags);
    unsigned high=(unsigned)(m>>55)&15u;
    if(!(high&2u)) m&=UINT64_C(0x00ffffffffffffff);
    else {
        unsigned shift=(high&4u)?2u:1u;
        m&=UINT64_C(0x03ffffffffffffff);
        uint64_t lost=m&((UINT64_C(1)<<shift)-1u);
        m=(m>>shift)|(lost!=0);
        exp+=((high&12u)==12u)?2u:1u;
    }
    unsigned shift=single?32:3;
    uint64_t step=UINT64_C(1)<<shift,mask=step-1,rem=m&mask;
    bool neg=(flags&0x80000000u)!=0;
    bool up=T.fp.round==0?(rem>step/2||(rem==step/2&&(m&step))):
        T.fp.round==1?!neg&&rem:T.fp.round==2?neg&&rem:false;
    m=(m&~mask)+(up?step:0);
    if(m>=UINT64_C(0x0100000000000000)){m>>=1;exp++;}
    /* Extended positive exponent overflow selects the infinity or maximal
     * finite encoding according to the guest rounding direction. */
    unsigned max_exp=single?255u:2047u;
    if(exp>=max_exp && exp<=0x1000u) {
        bool infinity=T.fp.round==0 || (T.fp.round==1&&!neg) || (T.fp.round==2&&neg);
        return fp_raw_pack(infinity?max_exp:max_exp-1,
            infinity?UINT64_C(0x0080000000000000):(UINT64_C(0x0100000000000000)-step),flags);
    }
    return fp_raw_pack(exp,m,flags);
}
/* FP diagnostic micro-entry A9: control word in A, entry in B.
 * Model the independently characterized constant-exponent controls of
 * the exponent ALU, plus the observed split mantissa/exponent stack
 * shifts. Unknown controls remain explicit unsupported operations.
 * The table is a measured functional decode, not the original microcode. */
static const struct { uint16_t control,single_exp,double_exp; } fp_exp_controls[]={
    {0x013,0x0000,0x0000},
    {0x014,0x0002,0x0002},
    {0x015,0x1fff,0x1fff},
    {0x016,0x1fff,0x1fff},
    {0x017,0x00b3,0x0433},
    {0x025,0x0019,0x0037},
    {0x027,0x0098,0x0436},
    {0x028,0x00fe,0x07fe},
    {0x029,0x007f,0x03ff},
    {0x02a,0x1f02,0x1802},
    {0x02b,0x0019,0x0037},
    {0x02e,0x0005,0x0005},
    {0x050,0x0005,0x0005},
    {0x062,0x0001,0x0001},
    {0x064,0x1ffe,0x1ffe},
    {0x068,0x0005,0x0005},
    {0x073,0x0005,0x0005},
    {0x07c,0x0005,0x0005},
    {0x082,0x003f,0x003f},
    {0x083,0x0007,0x0016},
    {0x091,0x0002,0x0002},
    {0x09c,0x00ff,0x07ff},
    {0x0a7,0x0005,0x0005},
    {0x0a8,0x003e,0x003e},
    {0x0a9,0x0005,0x0005},
    {0x0b2,0x009e,0x041e},
    {0x0b3,0x009e,0x041e},
    {0x0bd,0x0020,0x0020},
    {0x0be,0x0020,0x0020},
    {0x0c0,0x009e,0x041e},
    {0x0d4,0x0015,0x0015},
    {0x0d8,0x00be,0x043e},
    {0x0da,0x0015,0x0015},
    {0x15b,0x0003,0x000c},
    {0x15d,0x0096,0x0433},
    {0x168,0x009e,0x041e},
};
static bool fp_diag_exponent(uint32_t control,uint32_t entry)
{
    if(entry!=0x1e || !T.fp.diagnostic_mode) return false;
    unsigned i;
    for(i=0;i<sizeof fp_exp_controls/sizeof fp_exp_controls[0];i++)
        if(fp_exp_controls[i].control==control) break;
    if(i==sizeof fp_exp_controls/sizeof fp_exp_controls[0]) return false;
    fp_value a=fp_as_raw(T.fp.r[0]),b=fp_as_raw(T.fp.r[1]);
    unsigned exp=a.wide?fp_exp_controls[i].double_exp:fp_exp_controls[i].single_exp;
    uint64_t m=fp_raw_mantissa(a);
    uint64_t latched=T.fp.diag_mantissa_valid?T.fp.diag_mantissa:m;
    uint64_t m15=(latched+(latched>>1))&UINT64_C(0x07ffffffffffffff);
    switch(control){
    case 0x82:
        T.fp.r[0]=fp_raw_pack(fp_raw_exp(b),m,b.rawflags);
        T.fp.r[1]=fp_raw_pack(fp_raw_exp(a),m15,a.rawflags);
        break;
    case 0x62:
        for(unsigned j=0;j<3;j++){
            fp_value v=fp_as_raw(T.fp.r[j]);
            T.fp.r[j]=fp_raw_pack(1,fp_raw_mantissa(v),v.rawflags);
        }
        break;
    case 0xa8: fp_pop();break;
    case 0x15d:
        fp_pop();
        T.fp.r[1]=fp_raw_pack(fp_raw_exp(a),m15,a.rawflags);
        break;
    case 0x15b:
        T.fp.r[1]=fp_raw_pack(fp_raw_exp(b),m15,b.rawflags);
        break;
    }
    fp_push(fp_raw_pack(exp,0,0));
    T.fp.round=0;T.fp.diagnostic_round=1;
    return true;
}
/* Diagnostic save/restore entries preserve the FP register bank and
 * control state independently of the intervening working registers. */
static void fp_diag_save(void)
{
    memcpy(T.fp.saved,T.fp.r,sizeof T.fp.saved);
    T.fp.saved_error=T.fp.error;
    T.fp.saved_round=T.fp.round;
    T.fp.saved_diag_round=T.fp.diagnostic_round;
    T.fp.error=0;T.fp.round=0;T.fp.diagnostic_round=1;
}
static void fp_diag_restore(void)
{
    memcpy(T.fp.r,T.fp.saved,sizeof T.fp.r);
    T.fp.error=T.fp.saved_error;
    T.fp.round=T.fp.saved_round;
    T.fp.diagnostic_round=T.fp.saved_diag_round;
    T.fp.sqrt_pending=0;T.fp.rem_steps=0;
}
static void fp_diag_scratch(unsigned sel)
{
    if(sel<=0x1c){
        fp_value a=fp_as_raw(T.fp.r[0]);
        uint64_t bits=a.rawbits;
        uint32_t flags=0;
        if(sel==0x1b) {
            bits&=UINT64_C(0x7fe0000000000000);
            flags=a.rawflags&0x160000u;
        } else {
            bits&=UINT64_C(0x000fffffffffffff);
            flags=a.rawflags&0x7fu;
        }
        T.fp.scratch[sel-0x1a]=fp_raw(bits,flags);
        fp_pop();
    }else fp_push(T.fp.scratch[sel-0x1d]);
}
static void fp_write(uint32_t p,fp_value v,unsigned wide)
{
    if(wide && !v.wide) {
        /* Store the single register's unrebiased exponent and aligned
         * significand, exactly as seen through the double-width port. */
        v=fp_as_raw(v);
        uint32_t f=v.rawflags;
        uint32_t hi=((uint32_t)(v.rawbits>>32)&0x7fefffffu)|(f&0x80000000u);
        if((f&0x100008u)==0x100008u) hi|=0x100000u;
        wr32(p,(uint32_t)v.rawbits);
        wr32(p+4,hi);
        return;
    }
    wr32(p,(uint32_t)v.bits);
    if(wide) wr32(p+4,(uint32_t)(v.bits>>32));
}
static bool fp_isnan(fp_value v)
{
    return v.wide ? ((v.bits&UINT64_C(0x7fffffffffffffff))>UINT64_C(0x7ff0000000000000)) :
        ((v.bits&0x7fffffffU)>0x7f800000U);
}
static bool fp_nonfinite(fp_value v)
{
    return v.wide ? ((v.bits&UINT64_C(0x7ff0000000000000))==UINT64_C(0x7ff0000000000000)) :
        ((v.bits&0x7f800000U)==0x7f800000U);
}
static fp_value fp_binary(unsigned op,fp_value b,fp_value a)
{
    if(a.wide!=b.wide) { T.fp.error=1; return b; }
    /* T805 reference arithmetic preserves NaN payloads, including
     * signaling encodings. Do not let host arithmetic choose the NaN.
     * b is the left operand; a is the right operand. */
    if(op==0x87 || op==0x89 || op==0x8b || op==0x8c) {
        if(fp_nonfinite(a)||fp_nonfinite(b)) T.fp.error=1;
        uint64_t sign=a.wide?UINT64_C(0x8000000000000000):0x80000000u;
        uint64_t exp=a.wide?UINT64_C(0x7ff0000000000000):0x7f800000u;
        uint64_t frac=sign-1-exp;
        bool an=fp_isnan(a),bn=fp_isnan(b);
        if(an||bn) {
            bool right=an&&(!bn||(a.bits&frac)>(b.bits&frac));
            fp_value result=right?a:b;
            if(op==0x89&&right) result.bits^=sign;
            if(op==0x8b||op==0x8c)
                result.bits=(result.bits&~sign)|((a.bits^b.bits)&sign);
            return result;
        }
        uint64_t am=a.bits&~sign,bm=b.bits&~sign;
        unsigned invalid=0;
        bool opposite=((a.bits^b.bits)&sign)!=0;
        if((op==0x87||op==0x89)&&am==exp&&bm==exp
           &&opposite==(op==0x87)) invalid=1;
        else if(op==0x8b&&((am==exp&&bm==0)||(bm==exp&&am==0))) invalid=2;
        else if(op==0x8c&&am==exp&&bm==exp) invalid=4;
        else if(op==0x8c&&am==0&&bm==0) invalid=8;
        if(invalid) return (fp_value){.bits=exp|((uint64_t)invalid<<(a.wide?48:19)),.wide=a.wide,.initialized=1};
    }
    if(a.wide) {
        volatile double x=fp_d(b), y=fp_d(a), z;
        switch(op) {
        case 0x87: z=x+y; break;
        case 0x89: z=x-y; break;
        case 0x8b: z=x*y; break;
        case 0x8c: z=x/y; break;
        default: z=remainder(x,y); break;
        }
        return fp_double(z);
    } else {
        volatile float x=fp_s(b), y=fp_s(a), z;
        switch(op) {
        case 0x87: z=x+y; break;
        case 0x89: z=x-y; break;
        case 0x8b: z=x*y; break;
        case 0x8c: z=x/y; break;
        default: z=remainderf(x,y); break;
        }
        return fp_single(z);
    }
}
/* FPREMFIRST/STEP: the architecture exposes a completion flag, and
 * divides long reductions into steps. The reference processes up to 32
 * exponent positions per iteration. Compute the final IEEE remainder
 * once, retaining it privately across instruction steps. The arithmetic
 * microregister contents during a pending operation are not emulated.
 * Each pending state belongs to this processor and its saved FP context. */
static unsigned fp_rem_iterations(fp_value b,fp_value a)
{
    double x=fp_d(b), y=fp_d(a);
    if(!isfinite(x)||!isfinite(y)||x==0||y==0) return 0;
    int gap=ilogb(fabs(x))-ilogb(fabs(y));
    return gap>32 ? (unsigned)(gap-1)/32u : 0;
}
static fp_value fp_rem_result(fp_value b,fp_value a)
{
    if(a.wide!=b.wide) { T.fp.error=1; return b; }
    uint64_t sign=a.wide?UINT64_C(0x8000000000000000):0x80000000u;
    uint64_t exp=a.wide?UINT64_C(0x7ff0000000000000):0x7f800000u;
    uint64_t frac=sign-1-exp;
    bool an=fp_isnan(a),bn=fp_isnan(b);
    uint64_t am=a.bits&~sign,bm=b.bits&~sign;
    if(fp_nonfinite(a)||fp_nonfinite(b)||am==0) T.fp.error=1;
    if(an||bn) return an&&(!bn||(a.bits&frac)>(b.bits&frac))?a:b;
    /* Distinct reference exception encodings: infinite dividend takes
     * precedence over a zero divisor. */
    if(bm==exp) return (fp_value){.bits=exp|(a.wide?UINT64_C(0x80000000000):0x4000u),.wide=a.wide,.initialized=1};
    if(am==0) return (fp_value){.bits=exp|(a.wide?UINT64_C(0x40000000000):0x2000u),.wide=a.wide,.initialized=1};
    if(am==exp) return b;
    return fp_binary(0x8f,b,a);
}
/* FPREM leaves the remainder in FA and the quotient fragment in FB.
 * Extract the integral quotient using binary significands, avoiding overflow
 * even when the operands differ by hundreds of binary exponents. The
 * T805 quotient register retains 26 bits for a short single reduction
 * and at most 33 bits for a short double reduction. Long reductions leave
 * upper bits of the normalized divisor significand in the quotient
 * register; only the five low quotient bits are overwritten before the
 * final nearest-even increment. These diagnostic-visible fragments are
 * not full mathematical quotients. */
static fp_value fp_rem_quotient(fp_value b,fp_value a)
{
    uint64_t sign=a.wide?UINT64_C(0x8000000000000000):0x80000000u;
    uint64_t exp=a.wide?UINT64_C(0x7ff0000000000000):0x7f800000u;
    if(a.wide!=b.wide || fp_isnan(a)||fp_nonfinite(b)||(a.bits&~sign)==0)
        return (fp_value){.bits=exp|(a.wide?UINT64_C(0x20000000000):0x1000u),.wide=a.wide,.initialized=1};
    uint64_t signbit=(a.bits^b.bits)&sign;
    double x=fabs(fp_d(b)),y=fabs(fp_d(a));
    if(x==0 || !isfinite(y)) return (fp_value){.bits=signbit,.wide=a.wide,.initialized=1};
    int ex,ey;
    uint64_t mx=(uint64_t)ldexp(frexp(x,&ex),53);
    uint64_t my=(uint64_t)ldexp(frexp(y,&ey),53);
    int gap=ex-ey;
    bool long_rem=gap>32;
    unsigned width=long_rem?5:(a.wide?33:29);
    uint64_t mask=(UINT64_C(1)<<width)-1,q=0;
    if(gap==-1) q=mx>my;
    else if(gap>=0) {
        uint64_t r=mx;
        for(int i=gap;i>=0;i--) {
            unsigned bit=r>=my;
            if(bit) r-=my;
            q=((q<<1)|bit)&mask;
            if(i) r<<=1;
        }
        bool increment=r*2>my || (r*2==my && (q&1));
        if(long_rem) {
            /* Long-reduction shift-register residue. The increment acts
             * on the entire fragment; a carry out of the low five bits
             * is retained, not masked away. */
            uint64_t residue=a.wide
                ? (my<<7)&((UINT64_C(1)<<59)-1)
                : ((my>>29)<<6)&((UINT64_C(1)<<29)-1);
            q=(residue|q)+increment;
        } else if(increment) q=(q+1)&mask;
    }
    /* The quotient shifter retains three extra high bits which are not
     * part of the stored result. If only those bits are set, the hardware
     * normalizer runs out of its 64 shifts and emits the exhausted
     * exponent rather than an ordinary zero (independently observed for
     * multiples of 2^26 and divisor residue in both precisions). */
    unsigned visible=a.wide?56:26;
    uint64_t raw=q;
    q&=(UINT64_C(1)<<visible)-1;
    if(!q && raw) {
        fp_value result=a.wide?fp_double(ldexp(1.0,(int)visible-64)):fp_single(ldexpf(1.0f,(int)visible-64));
        result.bits|=signbit;
        return result;
    }
    /* The result register discards excess quotient bits toward zero,
     * without relying on the host's active floating-point rounding mode. */
    unsigned precision=a.wide?53:24,shift=0;
    while((q>>shift)>=(UINT64_C(1)<<precision)) shift++;
    q=(q>>shift)<<shift;
    fp_value result=a.wide?fp_double((double)q):fp_single((float)q);
    result.bits|=signbit;
    return result;
}
/* FPUNOROUND is a precision-field operation, not a saturating IEEE
 * cast. Copy the sign, truncate the significand and rebias the exponent
 * modulo 256. A zero exponent field is preserved (including subnormals).
 * Ordinary numerical narrowing remains FPUR64TOR32. */
static fp_value fp_no_round(fp_value a)
{
    if(!a.wide) return a;
    uint32_t exponent=(uint32_t)((a.bits>>52)&0x7ffu);
    if(exponent) exponent=(exponent-896u)&255u;
    uint32_t bits=(uint32_t)(a.bits>>32)&0x80000000u;
    bits|=(exponent<<23)|((uint32_t)(a.bits>>29)&0x7fffffu);
    return (fp_value){.bits=bits,.wide=0,.initialized=1};
}
static bool fp_sqrt_error(fp_value a)
{
    uint64_t sign=a.wide?UINT64_C(0x8000000000000000):0x80000000u;
    return fp_nonfinite(a)||((a.bits&sign)!=0&&(a.bits&~sign)!=0);
}
static fp_value fp_unary(unsigned sel,fp_value a)
{
    /* sqrt sequence is functionally completed at sqrtlast, not stepped.
     * The first instruction has already latched the guest error. */
    if(sel==3) {
        uint64_t sign=a.wide?UINT64_C(0x8000000000000000):0x80000000u;
        if(fp_isnan(a)) return a;
        if((a.bits&sign)&&(a.bits&~sign))
            return (fp_value){.bits=a.wide?UINT64_C(0x7ff0800000000000):0x7f840000u,.wide=a.wide,.initialized=1};
    }
    if(a.wide) {
        volatile double x=fp_d(a),z;
        switch(sel) {
        case 3: z=sqrt(x); break;
        case 9: z=scalbn(x,-32); break;
        case 10: z=scalbn(x,32); break;
        case 0x11: z=x*0.5; break;
        case 0x12: z=x*2.0; break;
        default: z=rint(x); break;
        }
        return fp_double(z);
    } else {
        volatile float x=fp_s(a),z;
        switch(sel) {
        case 3: z=sqrtf(x); break;
        case 9: z=scalbnf(x,-32); break;
        case 10: z=scalbnf(x,32); break;
        case 0x11: z=x*0.5f; break;
        case 0x12: z=x*2.0f; break;
        default: z=rintf(x); break;
        }
        return fp_single(z);
    }
}
/* Return false for unimplemented operations; never invent successful results. */
static bool fp_operate(uint32_t op)
{
    uint32_t p,sel=0;
    fp_value a=T.fp.r[0],b=T.fp.r[1],v;
    fenv_t env;
    bool check=false,handled=true;
    static const int modes[]={FE_TONEAREST,FE_UPWARD,FE_DOWNWARD,FE_TOWARDZERO};
    if(op==0xab) {
        sel=T.A;
        switch(sel) {
        case 4: case 5: case 6: T.fp.round=sel-3; T.fp.diagnostic_round=sel==6?0:sel-2; pop(); return true;
        case 0x22: T.fp.round=0; T.fp.diagnostic_round=1; pop(); return true;
        case 0x22c: T.fp.diagnostic_mode=1; pop(); return true;
        case 0x14: T.fp.round=0; T.fp.diagnostic_round=1;pop();return true;
        case 0x2c: fp_diag_save();pop();return true;
        case 0x30: fp_diag_restore();pop();return true;
        case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f:
            fp_diag_scratch(sel);T.fp.round=0;T.fp.diagnostic_round=1;pop();return true;
        case 0x23: T.fp.error=1; T.fp.round=0; T.fp.diagnostic_round=1; pop(); return true;
        case 0x9c: T.fp.error=0; T.fp.round=0; T.fp.diagnostic_round=1; pop(); return true;
        }
    }
    /* Prevent host sticky exceptions, rounding, or traps from leaking across
     * guest processors or into the 680x0 emulator. */
    if(feholdexcept(&env)!=0) { bad(op); return true; }
    if(fesetround(modes[T.fp.round&3])!=0) { fesetenv(&env); bad(op); return true; }
    switch(op) {
    case 0xa9: handled=fp_diag_exponent(T.A,T.B); if(handled){pop();pop();}break;
    case 0x80: fp_store_test(T.A,a); fp_pop(); pop();break;
    case 0x85: fp_push(fp_load_test(T.A)); T.fp.diag_mantissa=fp_raw_mantissa(T.fp.r[0]);T.fp.diag_mantissa_valid=1;pop();break;
    case 0x82: case 0x86:
        p=T.A+T.B*(op==0x82?8u:4u);
        fp_push(fp_read(p,op==0x82));T.fp.diag_mantissa=fp_raw_mantissa(fp_as_raw(T.fp.r[0]));T.fp.diag_mantissa_valid=1;pop();pop();break;
    case 0x8a: case 0x8e:
        fp_push(fp_read(T.A,op==0x8a));T.fp.diag_mantissa=fp_raw_mantissa(fp_as_raw(T.fp.r[0]));T.fp.diag_mantissa_valid=1;pop();break;
    case 0x84: case 0x88:
        fp_write(T.A,a,op==0x84); fp_pop(); pop(); break;
    case 0x87: case 0x89: case 0x8b: case 0x8c:
        v=fp_binary(op,b,a); fp_pop(); T.fp.r[0]=v; check=true;
        break;
    case 0x8f: /* FPREMFIRST */
        T.fp.rem_result=fp_rem_result(b,a);
        T.fp.rem_quotient=fp_rem_quotient(b,a);
        T.fp.rem_steps=(uint8_t)(a.wide==b.wide?fp_rem_iterations(b,a):0);
        if(!T.fp.rem_steps) {
            T.fp.r[0]=T.fp.rem_result; T.fp.r[1]=T.fp.rem_quotient;
        }
        push(T.fp.rem_steps==0);
        break;
    case 0x90: /* FPREMSTEP */
        if(!T.fp.rem_steps) { handled=false; break; }
        if(--T.fp.rem_steps==0) {
            T.fp.r[0]=T.fp.rem_result; T.fp.r[1]=T.fp.rem_quotient;
        }
        push(T.fp.rem_steps==0);
        break;
    case 0x83: /* Architectural FPCHKERR: transfer sticky FP flag to Error. */
        if(T.fp.error) set_error();
        break;
    case 0x91: push(fp_isnan(a)); break;
    case 0x92: push(!fp_isnan(a)&&!fp_isnan(b)); break;
    case 0x93: push(fp_nonfinite(a)); break;
    case 0x94: case 0x95:
        if(fp_isnan(a)||fp_isnan(b)) { push(0); T.fp.error=1; }
        else { push(op==0x94?fp_d(b)>fp_d(a):fp_d(b)==fp_d(a)); }
        fp_pop(); fp_pop(); break;
    case 0x96: case 0x98: case 0x9a:
        p=rd32(T.A); pop();
        if(op==0x9a) { volatile uint32_t n=p; fp_push(fp_double((double)n)); }
        else if(op==0x98) { volatile int32_t n=(int32_t)p; fp_push(fp_double((double)n)); }
        else { volatile int32_t n=(int32_t)p; volatile float z=(float)n; fp_push(fp_single(z)); }
        check=true; break;
    case 0x9c: push(!T.fp.error); T.fp.error=0; break;
    case 0x9d: case 0xa1:
        T.fp.r[0]=fp_nonfinite(a)?a:fp_unary(0,a); check=true;
        if(op==0x9d) {
            double x=fp_d(T.fp.r[0]);
            if(!isfinite(x)||x< -2147483648.0||x>=2147483648.0) T.fp.error=1;
        }
        break;
    case 0x9e: {
        double x=fp_d(a);
        /* The store extracts the low 32 bits of the integral floor.
         * Conversion/check instructions, not this store, flag range errors. */
        uint32_t bits=0;
        if(isfinite(x)) {
            double r=fmod(floor(x),4294967296.0);
            if(r<0) r+=4294967296.0;
            bits=(uint32_t)r;
        }
        wr32(T.A,bits); fp_pop(); pop(); break;
    }
    case 0x9f: case 0xa0: fp_push((fp_value){.bits=0,.wide=op==0xa0,.initialized=1}); break;
    case 0xa3: fp_push(a); break;
    case 0xa4: T.fp.r[0]=b; T.fp.r[1]=a; break;
    case 0xa6: case 0xa8: case 0xaa: case 0xac:
        v=fp_read(T.A,op==0xa6||op==0xa8); pop();
        T.fp.r[0]=fp_binary((op==0xa6||op==0xaa)?0x87:0x8b,a,v); check=true; break;
    case 0xab:
        switch(sel) {
        case 1:
            T.fp.sqrt_pending=1;
            if(fp_sqrt_error(a)) T.fp.error=1;
            break;
        case 2: if(!T.fp.sqrt_pending) handled=false; break;
        case 3:
            if(!T.fp.sqrt_pending) { handled=false; break; }
            T.fp.sqrt_pending=0; T.fp.r[0]=fp_unary(sel,a); break;
        case 7: T.fp.r[0]=a.rawvalid?fp_raw_widen(a):fp_double(fp_d(a)); check=!a.rawvalid; break;
        case 0x10: T.fp.r[0]=fp_raw_round(fp_as_raw(a)); break;
        case 8: { volatile double x=fp_d(a); volatile float z=(float)x;
            T.fp.r[0]=fp_single(z); check=true; break; }
        case 9: case 10: case 0x11: case 0x12:
            T.fp.r[0]=fp_unary(sel,a); check=true; break;
        case 0x112: /* diagnostic rearrangement of the two top FP registers */
            v=fp_as_raw(a);T.fp.r[0]=b;
            T.fp.r[1]=fp_raw_pack(1,0,(v.rawflags&0x80000u)|((v.rawflags^fp_as_raw(b).rawflags)&0x80000000u));
            break;
        case 0x5e: /* diagnostic positive exponent-one value */
            v=fp_as_raw(a);T.fp.r[0]=fp_raw_pack(1,fp_raw_mantissa(v),(v.rawflags&~0x80000000u)|(T.fp.round==2?0x80000000u:0));
            break;
        case 0x61: case 0x66: /* diagnostic sign inversion */
            if(sel==0x66 && (T.fp.round==1 || T.fp.round==3)) break;
            T.fp.r[0]=a.rawvalid?fp_raw(a.rawbits,a.rawflags^0x80000000u):a;
            if(!a.rawvalid) T.fp.r[0].bits^=a.wide?UINT64_C(0x8000000000000000):0x80000000u;
            break;
        case 0xb:
            T.fp.r[0].rawvalid=0; T.fp.r[0].bits&=a.wide?UINT64_C(0x7fffffffffffffff):UINT64_C(0x7fffffff);
            if(fp_nonfinite(a)) T.fp.error=1;
            break;
        case 0xd: T.fp.r[0]=fp_no_round(a); break;
        case 0xe: case 0xf: {
            double x=fp_d(a);
            double limit=sel==0xe?2147483648.0:9223372036854775808.0;
            if(!isfinite(x)||x< -limit||x>=limit) T.fp.error=1;
            break;
        }
        default: handled=false; break;
        }
        if(handled) pop();
        break;
    default: handled=false; break;
    }
    if(check && (fetestexcept(FE_INVALID|FE_DIVBYZERO|FE_OVERFLOW)||fp_nonfinite(T.fp.r[0])))
        T.fp.error=1;
    if(fesetenv(&env)!=0) { bad(op); return true; }
    if(handled) {
        T.fp.round=0; T.fp.diagnostic_round=1;
        T.cyc+=4; /* functional estimate, deliberately not timing-accurate */
    }
    return handled;
}
