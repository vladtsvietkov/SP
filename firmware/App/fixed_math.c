#include "fixed_math.h"
#define ONE INT32_C(16777216)
/* Q24 evaluation of the same Magnus/B3950 formulas. Range reduction puts
 * logarithm's z=(x-1)/(x+1) in [0,1/3), so eight odd terms suffice. */
static int32_t log_ratio(uint32_t numerator,uint32_t denominator) {
    int shifts=0;
    while(numerator<denominator){numerator<<=1;shifts--;}
    while(numerator>=2U*denominator){denominator<<=1;shifts++;}
    int32_t z=(int32_t)((int64_t)(numerator-denominator)*ONE/(numerator+denominator));
    int32_t square=(int32_t)((int64_t)z*z/ONE),term=z,sum=z;
    for(unsigned divisor=3;divisor<=15;divisor+=2){
        term=(int32_t)((int64_t)term*square/ONE);sum+=term/(int32_t)divisor;
    }
    return 2*sum+shifts*INT32_C(11629080); /* round(ln(2)*2^24) */
}
static int32_t exponential(int32_t x) {
    int32_t term=ONE,sum=ONE;
    /* x is 0..3.006; the omitted Taylor remainder is below 5e-7. */
    for(unsigned divisor=1;divisor<=16;divisor++){
        term=(int32_t)(((int64_t)term*x+((int64_t)ONE*divisor)/2)/((int64_t)ONE*divisor));
        sum+=term;
    }
    return sum;
}
static int32_t rounded(int64_t numerator,int64_t denominator) {
    return (int32_t)((numerator+(numerator<0?-denominator/2:denominator/2))/denominator);
}
int dw_fixed_ntc(uint16_t raw,int32_t *centi) {
    if(!raw||raw>=4095)return 0;
    int32_t logarithm=log_ratio(raw,4095U-raw);
    int64_t denominator=(int64_t)logarithm*29815+INT64_C(395000)*ONE;
    int64_t numerator=INT64_C(100)*ONE*3950*29815;
    if(numerator<INT64_C(23315)*denominator||numerator>INT64_C(39815)*denominator)return 0;
    *centi=rounded(numerator,denominator)-27315;return 1;
}
int dw_fixed_dew(int32_t t,int32_t rh,int32_t surface,int32_t pressure,uint8_t valid,dw_fixed_result *out) {
    if(valid!=7||t<0||t>500||rh<10||rh>1000||surface< -4000||surface>12500||pressure<30000||pressure>110000)return 0;
    int32_t a=(int32_t)((INT64_C(1762)*t*ONE)/(10*(24312+10*t)));
    int32_t g=a+log_ratio((uint32_t)rh,1000);
    int32_t dew=rounded(INT64_C(24312)*g,INT64_C(1762)*ONE/100-g);
    int64_t vapor=(INT64_C(6112)*exponential(a)*rh)/10000;
    int64_t remainder=(int64_t)pressure*ONE-vapor;
    if(remainder<=0)return 0;
    out->dew_cC=dew;out->margin_cC=surface-dew;
    out->mixing_cg_kg=rounded(INT64_C(62198)*vapor,remainder);return 1;
}
