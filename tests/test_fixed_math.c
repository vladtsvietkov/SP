#include "fixed_math.h"
#include "sensors.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
int main(void) {
    double max_dew=0,max_mix=0,max_ntc=0;
    unsigned checked=0,ntcs=0;
    int32_t pressures[]={30000,101325,110000};dw_fixed_result result;
    for(int t=0;t<=500;t++)for(int rh=10;rh<=1000;rh++){
        double air=t/10.0,humidity=rh/10.0;
        double a=17.62*air/(243.12+air),g=log(humidity/100.0)+a;
        double dew=243.12*g/(17.62-g),vapor=611.2*exp(a)*humidity/100;
        for(unsigned p=0;p<3;p++){
            assert(dw_fixed_dew(t,rh,2400,pressures[p],7,&result));
            double mixing=621.98*vapor/(pressures[p]-vapor);
            double d=fabs(result.dew_cC/100.0-dew),w=fabs(result.mixing_cg_kg/100.0-mixing);
            if(d>max_dew)max_dew=d;if(w>max_mix)max_mix=w;
            assert(d<=0.05&&w<=0.02);assert(result.margin_cC==2400-result.dew_cC);checked++;
        }
    }
    for(unsigned raw=0;raw<=4095;raw++){
        float old=0;int32_t centi=0;int valid=dw_fixed_ntc((uint16_t)raw,&centi);
        assert(valid==(ntc_decode((uint16_t)raw,&old)==DW_OK));
        if(valid){
            double reference=1/(log((double)raw/(4095-raw))/3950+1/298.15)-273.15;
            double difference=fabs(centi/100.0-reference);
            if(difference>max_ntc)max_ntc=difference;
            assert(difference<=0.01);ntcs++;
        }
    }
    assert(!dw_fixed_dew(-1,600,2400,101325,7,&result));
    assert(!dw_fixed_dew(501,600,2400,101325,7,&result));
    assert(!dw_fixed_dew(240,9,2400,101325,7,&result));
    assert(!dw_fixed_dew(240,1001,2400,101325,7,&result));
    assert(!dw_fixed_dew(240,600,2400,29999,7,&result));
    assert(!dw_fixed_dew(240,600,2400,110001,7,&result));
    assert(!dw_fixed_dew(240,600,-4001,101325,7,&result));
    assert(!dw_fixed_dew(240,600,12501,101325,7,&result));
    assert(!dw_fixed_dew(240,600,2400,101325,6,&result));
    printf("Q24 physical formulas PASS: %u T/RH/p points; max dew %.9f C (limit0.05), mixing %.9f g/kg (limit0.02); %u NTC values max %.9f C; all4096 ADC validity decisions match original\n",checked,max_dew,max_mix,ntcs,max_ntc);
}
