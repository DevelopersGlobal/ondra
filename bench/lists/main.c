#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef long L;
static void sort(L*x,L lo,L hi){if(lo>=hi)return;L p=x[(lo+hi)/2],i=lo,j=hi;while(i<=j){while(x[i]<p)i++;while(x[j]>p)j--;if(i<=j){L t=x[i];x[i++]=x[j];x[j--]=t;}}sort(x,lo,j);sort(x,i,hi);}
int main(){L n=20000000;L*p=malloc(8*(n+1));for(L i=0;i<=n;i++)p[i]=i>1;for(L i=2;i*i<=n;i++)if(p[i])for(L j=i*i;j<=n;j+=i)p[j]=0;L c=0;for(L i=0;i<=n;i++)c+=p[i];printf("%ld\n",c);
L m=5000000,*x=malloc(8*m),s=42;for(L i=0;i<m;i++){s=(s*1103515245+12345)%2147483648;x[i]=s;}sort(x,0,m-1);printf("%ld\n%ld\n",x[0],x[2500000]);
char*b=malloc(6000001);L k=0;for(L i=0;i<3000000;i++){memcpy(b+k,"ab",2);k+=2;}b[k]=0;printf("%zu\n",strlen(b));}
