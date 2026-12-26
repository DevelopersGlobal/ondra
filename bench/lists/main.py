import sys
sys.setrecursionlimit(10000)
n=20000000
p=[i>1 for i in range(n+1)]
i=2
while i*i<=n:
    if p[i]:
        j=i*i
        while j<=n: p[j]=False; j+=i
    i+=1
print(sum(p))
def sort(x,lo,hi):
    if lo>=hi: return
    pv=x[(lo+hi)//2]; i=lo; j=hi
    while i<=j:
        while x[i]<pv: i+=1
        while x[j]>pv: j-=1
        if i<=j: x[i],x[j]=x[j],x[i]; i+=1; j-=1
    sort(x,lo,j); sort(x,i,hi)
x=[]; s=42
for _ in range(5000000): s=(s*1103515245+12345)%2147483648; x.append(s)
sort(x,0,len(x)-1); print(x[0]); print(x[2500000])
b=""
for _ in range(3000000): b+="ab"
print(len(b))
