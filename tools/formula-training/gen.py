"""Formula text for training: weak spots of old typeset mathematics + public formulas. One LaTeX string per item, in two spellings: what TeX sets, and the label the reader must produce."""
import random,re,os
L=os.path.expanduser('~/formula-lab/'); R=random
low='abcdefghijklmnopqrstuvwxyz'; up='ABCDEFGHIJKLMNOPQRSTUVWXYZ'; gr=r'\alpha \beta \gamma \delta \epsilon \zeta \eta \theta \kappa \lambda \mu \nu \xi \pi \rho \sigma \tau \phi \chi \psi \omega'.split(); gr=[x+' ' for x in gr]; GR=r'\Gamma \Delta \Theta \Lambda \Xi \Pi \Sigma \Phi \Psi \Omega'.split(); GR=[x+' ' for x in GR]
c=R.choice
def V(x=None): return r'\B{%s}'%(x or c('ttttjjjjjjiiiikknnmmrrrruuuvvvwwpppbbbddaaabcefghlopqsxyz'))
def num(): return c(['0','1','1','2','2','3','4','5','6','7','8','9','10','12','13','15','24','36','60','90','100','180','360'])
def sm(): return c(['1','2','3','4','i','j','k','n','m','0','r'])
def var(): return c(['a','b','c','d','e','f','g','h','k','l','m','n','p','q','r','s','t','u','v','w','x','y','z','x','y','z','a','b','c','A','B','C','D','P','Q','R','O','F','G','K','M','N','X','Y','Z']) if R.random()<.8 else c(gr)
half=lambda: c([r'\hf{1}{2}']*6+[r'\hf{1}{3}',r'\hf{1}{4}',r'\hf{3}{4}',r'\hf{2}{3}',r'\hf{1}{6}',r'\hf{3}{2}',r'\hf{1}{8}',r'\hf{\pi}{2}',r'\hf{1}{5}'])
def idx(): return R.choice([sm(),sm(),c(gr),c('ijk')+c('ijk'),c(gr[:3])+' '+c(gr[:3]),'1'+c('12i'),'2'+c('12i'),'n+1','n-1','k+1','2n','12','11','22'])
def sc(b,p=.5):
    r=R.random()
    if r<p*.45: return b+'_{'+idx()+'}'
    if r<p*.8: return b+'^{'+c(['2','2','2','3','n','-1','i','j','k',"T",'4','-k','n+1',c(gr)])+'}'
    if r<p: return b+'_{'+idx()+'}^{'+c(['2','2','k','j','i','3',c(gr)])+'}'
    return b
def pr(b): return b+c(["","","'","'","''"])
def term(d=0):
    r=R.random()
    if r<.35: return sc(var())
    if r<.5: return sc(var())+sc(var())
    if r<.57: return num()+sc(var())
    if r<.63: return half()+c([sc(var()),r'\pi','('+expr(d+1,2)+')',V()])
    if r<.72: return '('+expr(d+1,2)+')'+c(['','','^{2}','^{2}','_{1}','_{2}','^{3}','^{n}'])
    if r<.8: return r'\frac{'+expr(d+1,2)+'}{'+expr(d+1,2)+'}' if d<2 else var()
    if r<.86: return c([r'\sin',r'\cos',r'\tan',r'\cot',r'\log',r'\sinh',r'\cosh',r'\sec'])+c(['','','^{2}'])+' '+c([var(),half()+var(),r'\theta',r'\phi',r'\alpha'])
    if r<.91: return c([r'\sqrt{',r'\rt{'])+c([var(),sc(var()),num()])+'}'
    if r<.95: return r'\bar{'+var()+'}'
    return pr(var())+pr(var())
def expr(d=0,n=None):
    n=n or c([1,2,2,3,3,4]); s=c(['','','','-'])+term(d)
    for _ in range(n-1): s+=' '+c('+++--')+' '+term(d)
    return s
def rel(): return c([' = ']*9+[' < ',' > ',r' \equiv ',r' \neq ',r' \le ',r' \ge ',r' \to '])
def end(): return c([',','.','.','',';',''])
def big(x): return c([r'\left(%s\right)']*6+[r'\left[%s\right]',r'\left|%s\right|',r'\left\{%s\right\}'])%x
def vt():
    return c([lambda:V()+r' \cdot '+V(),lambda:V()+r' \xx '+V(),lambda:sc(V(),.8),lambda:var()+V(),lambda:'['+V()+' '+V()+' '+V()+']',lambda:'['+sc(V(),.7)+r'\ '+sc(V(),.7)+r'\ '+sc(V(),.7)+']',lambda:r'\Sigma '+sc(var(),.9)+' '+sc(V(),.95),lambda:sc(V(),.8)+r' \cdot '+sc(V(),.8),lambda:sc(V(),.8)+r' \xx '+sc(V(),.8),lambda:'('+V()+r' \xx '+V()+r') \cdot '+V(),lambda:r'\dot{'+V()+'}',lambda:'d'+V(),lambda:r'|'+V()+'|^{2}',lambda:'|'+sc(V())+r' \xx '+sc(V())+'|',lambda:c(gr)+V(),lambda:r'\frac{'+sc(V())+'}{'+sc(var())+'}',lambda:r'\frac{\partial '+V()+r'}{\partial '+sc(var())+'}',lambda:V()+r'\,d'+var(),lambda:'('+sc(V())+r' \cdot '+V()+')_{'+c('ijk12')+'}'])()
def vec():
    s=c([vt,lambda:sc(V(),.6)])()
    for _ in range(c([1,1,2,2,3])): s+=c([' = ',' = ',' = ',' + ',' - '])+vt()
    if R.random()<.3: s+=r',\quad '+V()+' = '+vt()
    return s+end()
def ijk(): 
    a,b,d=c([('x','y','z'),('a','b','c'),('u','v','w'),(r'x_{\alpha}',r'y_{\alpha}',r'z_{\alpha}'),('X','Y','Z')]); return V()+' = '+a+r'\B{i} + '+b+r'\B{j} + '+d+r'\B{k}'+c(['',' = ('+a+','+b+','+d+')'])+end()
def hpow():
    b=c([lambda:'['+expr(1,c([2,3,4]))+']',lambda:'('+expr(1,c([2,3]))+')',lambda:'[s(s - a)(s - b)(s - c)]',lambda:r'|\kappa|',lambda:'|'+expr(1,2)+'|',lambda:var(),lambda:'['+''.join('('+expr(2,3)+')' for _ in range(c([1,2,3])))+']'])()
    return c(['',var()+' = ',c([r'\sin A',r'\Delta',var()])+' = '+c(['',half()])])+b+'^{'+c(['','','-'])+half()+'}'+c(['','','/'+num()+var(),' = '+expr(1,2),' '+var()])+end()
def bigp():
    f=lambda:big(c([r'\frac{%s}{%s}'%(c([r'\rt{g}',sc(var()),expr(2,2),'(%s)_{%s}'%(sc(var(),1),c('12'))]),sc(var(),.9))+c([' ',r' \Gamma_{%s}^{%s}'%(c(['11','12','1i','ij','22']),c('12k'))]),expr(1,3),r'-\frac{(%s)_{%s}}{%s%s}'%(sc(var(),1),c('12'),c(['','2']),sc(var(),1)),r'\frac{1}{%s} + \frac{1}{%s}'%(sc(var(),.8),sc(var(),.8))]))+c(['','_{1}','_{2}','_{j}','_{i}','^{2}','^{n}','^{2}'])
    s=c([r'\rt{g}\,K',sc(var()),'-g_{1}g_{2}K',expr(1,1)])+' = '+f()
    for _ in range(c([0,1,1,2])): s+=c([' + ',' - ',' = ','',' ']) +f()
    return s+end()
def cont():
    d=c(['1','1','a_{1}','c','-c^{-1}','2','x']); s=c(['1','a','ac^{-1}',r'\tau',c('abcn')])
    for _ in range(c([1,2,3,3,4])): s+=c([' + ','']) if False else ''; 
    n=c([1,2,3,4]); s+=' + '+' '.join(r'\frac{1}{%s +}'%c([d,d,'1']) for _ in range(n))+' '+c([r'\dots',r'\frac{1}{%s}'%expr(2,c([1,2])),r'\frac{1}{1 + 1}',r'\frac{1}{\tau}'])
    return c(['',c([r'\tau',r'\frac{az+b}{cz+d}',var()])+' = '])+s+c(['',' = '+r'\frac{%s}{%s}'%(num(),num()),' = '+var(),r' = \dots'])+end()
def cont2():
    x=c([r'\tau','x',r'\theta','a',r'\phi']); f=r'\frac{1}{%s +}'%c(['1','1','1','a','2']); k=c([1,2,3,3]); s=x+' = 1 + '+r'\frac{1}{%s}'%x
    for j in range(1,k+1): s+=' = 1 + '+' '.join([f]*j)+r' \frac{1}{%s}'%x
    if R.random()<.5: return s+c([r' = \dots',''])+end()
    p=['1','1 + 1 = 2',r'1 + \frac{1}{1 + 1} = \frac{3}{2}']+['1 + '+' '.join([r'\frac{1}{1 +}']*j)+r' \frac{1}{1 + 1} = \frac{%s}{%s}'%(num(),num()) for j in(1,2)]
    a=R.randint(0,3); return r',\quad '.join(p[a:a+c([2,3,4])])+c([',',r',\dots','.'])
def long():
    q=lambda:'('+var()+c([' - ',' + '])+var()+')'
    fr=lambda:r'\frac{%s}{%s}'%(sc(c([var(),r'\Delta'])),c([var()+c([' - ',' + '])+var(),sc(var(),.8)]))
    line=lambda:c([lambda:c([' + ',' - ']).join(sc(var(),.3)+q()+c(['',q()]) for _ in range(c([1,2,3]))),lambda:c([' + ',' - ']).join(fr() for _ in range(c([2,3,4]))),lambda:' + '.join(sc(c(['\\epsilon','\\eta','x','a']),1) for _ in range(c([3,4,5]))),lambda:'('+sc(var(),1)+' + '+sc(var(),1)+' + '+sc(var(),1)+')'+c(['','^{2}'])+c(['',' - '+sc(var(),1)]),lambda:c(['2','4',''])+var()+'('+expr(1,3)+')',lambda:expr(0,c([2,3,4,5])),lambda:vt()+' + '+vt()])()
    n=c([2,3,3,4,4,5]); rows=[c([lambda:sc(var()),lambda:num()+r'\Delta '+var(),lambda:q()+q(),lambda:'('+expr(1,3)+')('+expr(1,3)+')',vt])()+' &= '+line()]
    for _ in range(n-1): rows.append(c(['&= ']*5+[r'&\qquad + ',r'&\qquad - '])+line())
    return r'\begin{aligned}'+r' \\ '.join(rows)+end()+r'\end{aligned}'
def cols():
    n,k=c([2,3,3]),c([2,2,3]); W=lambda:''.join(sc(c('ABCDP'),1) if R.random()<.6 else c('ABCDP') for _ in range(c([1,2,3])))
    f=c([lambda i,j:'%s_{%d} = %s'%('abc'[j],i+1,W()),lambda i,j:sc(var(),.8)+' = '+expr(1,c([1,2])),lambda i,j:sc(V(),.9)+' = '+vt()])
    return r'\begin{array}{%s}'%(' '.join('l'*k))+r' \\ '.join(' & '.join(f(i,j)+(',' if (i,j)!=(n-1,k-1) else '.') for j in range(k)) for i in range(n))+r'\end{array}'
def gath():
    n=c([2,2,3]); f=c([eq,bigp,vec,ten,lambda:sc(var(),1)+r' = \frac{%s}{\{%s\}^{2}}'%(expr(1,2),expr(1,3))+end()]); return r'\begin{gathered}'+r' \\ '.join(f() for _ in range(n))+r'\end{gathered}'
def bmulti():
    a=c([r'\rt{g} K','-g_{1} g_{2} K',sc(var()),r'[\B{n} \B{t} \B{t}_{i}]',r'(\B{n} \xx \B{r}_{1}) \cdot \B{r}_{2}']); f=lambda:bigp().split(' = ',1)[1].rstrip(',.;')
    return r'\begin{aligned}'+a+' &= '+f()+r' \\ &= '+c([f,lambda:f()+c([' + ',' - '])+f(),lambda:expr(0,3)])()+end()+r'\end{aligned}'
def U(x=None): return r'\U{%s}'%(x or c('RRSTHIGXYABCQPNLJ'))
def grp():
    g=lambda:U()+c(['','','','_{1}','_{2}','_{3}','_{4}',"'_{1}","'_{2}",'^{-1}','^{a}','^{-b}','^{2}','^{n}','^{ad-bc}','^{x}','_{1}^{2}','_{2}^{2}'])
    w=lambda k=None:''.join(g() for _ in range(k or c([1,1,2,2,3,4])))
    p=lambda:'('+w(c([2,2,3]))+')^{'+c(['2','2','3','n','p','q','r','p_{1}','p_{2}','-1','-c','d','h'])+'}'
    t=lambda:c([w,w,p,lambda:p()+p(),lambda:w()+r' \cdot '+w()])()
    return c([lambda:t()+' = '+t(),lambda:' = '.join(t() for _ in range(c([2,3,4])))+' = 1',lambda:r',\quad '.join(t()+' = '+c(['1','1',t()]) for _ in range(c([1,2,3]))),lambda:c([', ',r',\quad ']).join(w(c([1,1,2])) for _ in range(c([3,4,5,6]))),lambda:t()+' = '+t()+' = '+t(),lambda:w()+r'\quad = '+w()+r'\quad \longleftrightarrow \quad '+var()+r'\text{ '+c(['lies on ','is parallel to ','is the midpoint of ','is perpendicular to '])+'}'+var()])()+end()
def proj():
    lw=R.random()<.12; P=lambda:c('ABCDEFPQRSTUVWXYZO').lower() if lw else c('ABCDEFPQRSTUVWXYZO'); n=c([1,3,3,3,4,4])
    sfx=lambda:c([lambda:'',lambda:"'",lambda:'_{0}',lambda:'_{1}'])(); 
    def W():
        q=R.random(); f=sfx() if q<.5 else ''; return ''.join((P() if R.random()<.6 else 'ABCDX'[k%5])+(f if q<.5 else c(["","","","'","_{1}","_{2}"])) for k in range(n))
    if R.random()<.15: W=lambda:''.join('P_{%s}'%c([0,1,2,3,4,5,6,8,9,10,11,12]) for _ in range(c([3,4])))
    op=lambda:c([r' \PJ ',r' \PJ ',r' \PS ',r' \PO{%s} ',r' \PO{%s} ',r' \PO{%s} '])
    def o(): x=op(); return x%(P()+c(['','','','_{1}',"'",'_{2}'])) if '%' in x else x
    s=W()
    for _ in range(c([1,1,1,2,2,3])): s+=o()+W()
    if R.random()<.2: s+=c([r'\quad\text{or}\quad ',r',\quad '])+W()+o()+W()
    return s+end()
def dt(cell,n=3,m=3,e='vmatrix'): return r'\begin{%s}'%e+r' \\ '.join(' & '.join(cell(i,j) for j in range(m)) for i in range(n))+r'\end{%s}'%e
def vecalg():
    v=lambda:V(c('abcdefgijkjrnpqtuvji'))+c(['','','',"'","''"]); x=r' \xx '; d=r' \cdot '
    a=lambda:c([lambda:'('+v()+x+v()+')'+x+v(),lambda:'('+v()+d+v()+')'+v(),lambda:'('+v()+x+v()+')'+d+'('+v()+x+v()+')',lambda:'('+v()+d+v()+')('+v()+d+v()+')',lambda:'('+v()+' + '+v()+')'+x+v(),lambda:r'\{('+v()+' + '+v()+')'+x+v()+r'\}'+d+v(),lambda:v()+d+'('+v()+x+v()+')',lambda:c('xyz')+v(),lambda:c('xyz')+'('+v()+x+v()+')'+x+v(),lambda:v()+x+v(),lambda:v()+d+v(),lambda:'['+v()+' '+v()+' '+v()+']',lambda:'(x\\B{e} + y\\B{f} + z\\B{g})',lambda:v()+d+v()+' '+v(),lambda:v()+d+v()+' |'+v()+'|'])()
    e=lambda:a()+' = '+c(['','','-'])+a()+c(['',c([' + ',' - '])+a()])+c(['',c([' + ',' - '])+a()])
    if R.random()<.12:
        p=lambda i:["","'","''"][i]; ab=c([('x','y','z'),('u','v','w'),('a','b','c')]); l=c('rqpt'); m=c('rqs'); q=R.random()
        A=dt(lambda i,j:ab[j]+p(i)); B=dt(lambda i,j:'xyz'[i]+p(j)); D=dt(lambda i,j:r'\B{%s}'%l+p(i)+r' \cdot \B{%s}'%m+p(j)); T=lambda l:r"[\B{%s}\ \B{%s}'\ \B{%s}'']"%(l,l,l)
        if q<.3: return T(l)+' = '+A+'.'
        if q<.8: return r'\begin{aligned}'+T(l)+T(m)+' &= '+A+B+r' \\ &= '+D+r'.\end{aligned}'
        return r"\B{r} \xx \B{r}' = "+' + '.join(dt(lambda i,j:t[j]+p(i),2,2)+r'\B{%s}'%u for t,u in (('yz','i'),('zx','j'),('xy','k')))
    if R.random()<.25: return r',\quad '.join(c([v,lambda:v()+x+v(),lambda:v()+d+v(),lambda:V(c('ijk'))+'^{2}'])()+' = '+c([v,lambda:'0','1'.__str__,lambda:v()+x+v(),lambda:r'\B{0}',lambda:c('xyz')])() for _ in range(c([2,3,4])))+end()
    if R.random()<.35: return r'\begin{aligned}'+a()+' &= '+a()+r' \\ &= '.join(['']+[a()+c([' + ',' - '])+a()+c(['',' = '+a()]) for _ in range(c([1,2,3]))])+end()+r'\end{aligned}'
    return e()+end()
HY=['sinh','cosh','tanh','coth','sech','csch','csch','sech','coth','arctan','arcsin','arccos','sin','cos','tan','cot','csc','sec','arccosh','log']
def hyp():
    f=lambda:r'\operatorname{%s}'%c(HY)+c(['','','^{2}'])+' '+c(['r','a','b','c','u','A','B','C',r'\theta',r'\phi',r'\psi',half()+c('ABabr'),r'(\theta - \theta_{0})','(k \\operatorname{coth} r)',r'\frac{\pi}{%s}'%c('pqr'),'2\\alpha','u^{1}','t'])
    p=lambda:c([f,f,lambda:f()+' '+f(),lambda:var()+f(),lambda:'e^{-%s}'%c('axru'),lambda:r'd\theta^{2}',lambda:r'\frac{%s}{%s}'%(f(),c([f(),var()])),lambda:r'\Pi(%s)'%c('axb'),lambda:num(),lambda:r'\frac{%s}{%s}'%(var(),var())+f()])()
    e=lambda:p()+c(['',c([' + ',' - '])+p()])+' = '+p()+c(['',c([' + ',' - '])+p()])
    return c([e,e,lambda:e()+r',\quad '+e(),lambda:e()+' = '+p()])()+end()
def integ():
    I=lambda:c([r'\int ',r'\int ',r'\int_{%s}^{%s} '%c([('0',r'2\pi'),('t_{1}','t_{2}'),('x_{1}','x_{2}'),(r'\theta_{1}',r'\theta_{2}'),('0','A'),(r'\pi - B','C'),('0','u^{1}')]),r'\iint ',r'\iint_{ABC} '])
    F=lambda:c([lambda:'r^{2}',lambda:r'\left(x\frac{dy}{dt} - y\frac{dx}{dt}\right)',lambda:'(x\\,dy - y\\,dx)',lambda:r'\left[1 + \left(\frac{dy}{dx}\right)^{2}\right]^{\hf{1}{2}}',lambda:r'\left[\left(\frac{dx}{dt}\right)^{2} + \left(\frac{dy}{dt}\right)^{2}\right]^{\hf{1}{2}}',lambda:r'K\,\rt{g}',lambda:r'(\rt{g})_{%s}'%c(['1','11']),lambda:r'\{1 - (\rt{g})_{1}\}',lambda:r'\frac{%s}{%s}'%(c(['dr','d\\operatorname{coth} r','du',r'\operatorname{csch}^{2} r\,dr']),c([r'\operatorname{sinh} r ',''])+r'\sqrt{%s}'%rad()),lambda:'K',lambda:expr(1,2)])()
    D=lambda:c([r'\,d\theta',r'\,dt',r'\,dx',r'\,dS',r'\,du^{1}\,du^{2}','',r'\,d\phi',r'\,ds'])
    t=lambda:c(['','',half(),'-'])+I()+F()+D()
    return c(['','',c(['s','A','S',r'\theta'])+' = '])+' = '.join(t() for _ in range(c([1,2,2,3])))+c(['','',' + '+t(),r' = A + B + C - \pi',r' = \theta_{0} + \operatorname{arccos}(k \operatorname{coth} r)'])+end()
def rad(): return c([r'h^{2} \operatorname{sinh}^{2} r - 1',r'h^{2} - \operatorname{csch}^{2} r',r'h^{2} + 1 - \operatorname{coth}^{2} r','a^{2} - b^{2}','1 + x^{2}','yz','zx','xy','x^{2} + y^{2}','s(s - a)','2gh',expr(1,2),expr(1,3)])
def roots():
    r=lambda:c([lambda:r'\sqrt{'+rad()+'}',lambda:r'\rt{'+c(['x','y','z','2','3','5','g','c','-1','10'])+'}'])(); f=lambda:c(['','2','a',r'\frac{b}{a}','2p\''])+r()+c(['',r' \cos \%s'%c(['alpha','beta','gamma'])])
    return c([lambda:f()+' = '+f()+c([' + ',' - '])+f(),lambda:r'\frac{'+f()+c([' + ',' - '])+num()+'}{'+num()+'} = '+c(['1.6180339887\\dots','0.9069\\dots',var()]),lambda:'('+f()+' - '+f()+')^{2} + ('+f()+' - '+f()+r')^{2} \ge 0',lambda:r'\frac{'+c([r'\pi','1',var()])+'}{'+num()+r()+'} = '+r()])()+end()
def summ():
    b=lambda:r'\binom{%s}{%s}'%(c(['m','r','n','i','k','m + 1','r + 1','n - 1','n + 1','m','r']),c(['0','1','2','3','n','j','n - 1','r','k']))
    S=lambda:c([r'\sum',r'\sg'])+'_{%s}^{%s} '%(c(['r = 0','r = 1','r = n - 1','0','1','n - 1','k = 1','i = 1','n = 0']),c(['m','n','m - 1',r'\infty','n - 1','k','m-1']))
    B=lambda:c([b,b,lambda:r'\left\{'+b()+' + '+b()+c(['',r' + \cdots + '+b()])+r'\right\}',lambda:r'\left\{1 + '+b()+r'\right\}',lambda:r'\left\{'+b()+' - '+b()+r'\right\}',lambda:'f(n - 1, r)',lambda:'P_{i-1}P_{i}',lambda:sc(var(),1)])
    t=lambda:c([lambda:S()+B()(),lambda:S()+B()(),b,b,lambda:'f(%s, %s)'%(c(['2','3','n']),c(['0','1','m','m - 1','m - 2','r'])),lambda:'(m - 1)',lambda:num()])()
    ch=lambda n:c([' + ',' + ',' - ']).join(t() for _ in range(n)); dd=lambda:t()+' + '+t()+c([r' + \cdots + ',r' + \dots + '])+t()
    q=R.random()
    if q<.4: return r'\begin{aligned}f(%s, m) &= '%c('23n')+r' \\ &= '.join(c([lambda:ch(c([1,2,3])),dd,dd,lambda:r'\cdots' if R.random()<.5 else ch(2)])() for _ in range(c([2,3,4,5,6])))+end()+r'\end{aligned}'
    return ch(c([1,2]))+' = '+c([lambda:ch(c([1,2,3])),dd])()+c(['',' = '+t()])+end()
def tens2():
    g=lambda:c('gbcagb'); i=lambda:c('ijkl'); T=lambda:(lambda a,b:c(['%s_{%s%s}','%s^{%s%s}','%s_{%s%s}'])%(g(),a,b) if R.random()<.75 else '%s_{%s}^{%s}'%(g(),a,b))(i(),i()); vv=lambda:c([lambda:r'\B{%s}_{%s}'%(c('rn'),i()),lambda:r'\B{%s}^{%s}'%(c('rn'),i()),lambda:r'\B{r}_{%s%s}'%(i(),i())])(); a=lambda:c('abuab')+c(['_','^'])+'{'+i()+'}'
    f=lambda:c(['','','-'])+c([lambda:r'\Sigma '+T()+' '+vv(),lambda:r'\Sigma\Sigma '+T()+' '+a()+' '+a(),lambda:r'\Sigma\Sigma '+T()+' '+T()+' '+T(),lambda:r'\Sigma '+T()+' '+T(),lambda:vv()+r' \cdot '+vv(),lambda:T(),lambda:r'\Sigma '+a()+' '+vv(),lambda:r'\Sigma\Sigma '+T()+' du^{'+i()+'} du^{'+i()+'}',lambda:T()+' '+vv()+' - '+T()+' '+vv(),lambda:r'\Sigma \epsilon_{%s%s} \rt{g}\,\B{r}^{%s}'%(i(),i(),i()),lambda:r'\epsilon_{%s%s} \rt{g}\,\B{n}'%(i(),i()),lambda:r'\Sigma '+a()+r' \frac{\partial}{\partial u^{%s}}'%i()+c(['',vv()]),lambda:r'\Sigma\Sigma '+a()+' '+a()+r' \frac{\partial^{2} \B{r}}{\partial u^{%s} \partial u^{%s}} \cdot \B{n}'%(i(),i()),lambda:r'\left('+a()+r' \frac{d}{ds} '+vv()+r'\right) \cdot \B{n}',lambda:r'\frac{\B{%s} \xx \B{%s}}{\rt{g}}'%(c(['r}_{1','r}_{2','n']),c(['r}_{1','r}_{2','n'])),lambda:vv()+r' \xx '+vv(),lambda:r'\dot{\B{t}}'])()
    if R.random()<.2: return r'\begin{aligned}'+f()+' &= '+f()+r' \\ &= '+f()+' = '+f()+end()+r'\end{aligned}'
    return ' = '.join(f() for _ in range(c([2,2,3,4])))+c(['',r',\quad '+f()+' = '+f()])+end()
def misc():
    A=lambda:c('ABCOPQR')+c(['',"'","''"]); w=lambda:A()+A(); s=lambda:c(['x','y','z','u','v','w'])+c(["'",""])+c(['','_{1}','_{2}','_{3}',r'_{\alpha}'])
    return c([lambda:r'\frac{%s}{%s} = \left(\frac{%s}{%s}\right)^{2}'%(w(),w(),A(),A()),lambda:r'\left(\frac{%s}{%s}%s %s \frac{%s}{%s}%s\right)^{2} + \left(\frac{%s}{%s}\right)^{2} = 1 + \left(\frac{z}{c}\right)^{2}'%(c('xy'),c('ab'),c([r'\cos \alpha',r'\sin \alpha']),c('+-'),c('xy'),c('ab'),c([r'\cos \alpha',r'\sin \alpha']),c('xy'),c('ab')),
     lambda:r',\quad '.join(s()+' = '+c([s,lambda:s()+' + c_{1}'+s(),lambda:'c'+s()])() for _ in range(c([2,3,3])))+c([';','?','.']),lambda:r',\quad '.join(r'(\pm 1, 0, \pm 1)'.replace('0',c(['0','1',r'\tau'])) if R.random()<.5 else '('+', '.join(c(['0','1',r'\pm 1',r'\pm \tau','2']) for _ in range(c([3,4])))+')' for _ in range(c([1,2,3]))),lambda:r',\quad '.join(r'\{%s\}'%', '.join(c('3456pqr') for _ in range(c([2,3,3]))) for _ in range(c([1,2,3]))),lambda:r'\lim \frac{%s}{%s} = \lim \frac{%s}{%s} = \frac{%s}{%s}'%(w(),w(),r'\Delta '+c('xyrs'),r'\Delta '+c('xyrs'),'d'+c('xyrs'),'d'+c('xyrs')),lambda:c(['s',r'\cos \phi'])+' = '+c([r'\sup ',r'\lim '])+big(r'\sg_{1}^{n} P_{i-1}P_{i}'),lambda:r'\frac{1}{q} + \frac{1}{r} - \frac{1}{2} : \frac{1}{r} : \frac{1}{p}',lambda:r'\left(%s, \frac{2k\pi}{%s}\right)'%(c('1ra'),c('npq')),lambda:r'\left(1 - \frac{2}{%s}\right)\pi'%c('pqn')+c(['',r' = \frac{2\pi}{q},\quad \frac{1}{p} + \frac{1}{q} = \frac{1}{2}']),lambda:r'\cos \frac{\pi}{%s} \csc \frac{\pi}{%s} = \cos \frac{\pi}{%s} \Big/ \sin \frac{\pi}{%s}'%tuple(c('pqr') for _ in range(4)),lambda:r'\angle %s = %s^{\circ} %s %s,\quad %s'%(w()+A(),num(),c('+-'),half()+c('ABC'),r'\alpha < 60^{\circ}'),lambda:r',\quad '.join(r'\%s = %s^{\circ} - '%(g,c(['60','90','180']))+half()+x for g,x in (('alpha','A'),('beta','B'),('gamma','C'))),lambda:r'{}_{%s}R^{2} = {}_{%s}R^{2} - \left(l \cot \frac{\pi}{p}\right)^{2}'%(c('123'),c('012')),lambda:r'\frac{%s}{%s} = %s'%(w(),w(),c([r'\tau',r'\mu',r'\lambda'])),lambda:r'\left(\frac{%s}{%s},\quad \frac{%s}{%s},\quad \frac{%s}{%s}\right)'%tuple(c([r'\Sigma t_{i}x_{i}','s_{1} + t_{1}','2','x_{1} + x_{2}',r'\Sigma t_{i}']) for _ in range(6)),lambda:r',\ '.join('[P_{%s}P_{%s}P_{%s}]'%tuple(c(['1','2','3','4','n','n-1','n-2']) for _ in range(3)) for _ in range(c([1,2,3]))),lambda:c('tT')+r'\B{t} - Wa\B{i} - Ws\B{j} = \B{0}',lambda:r'\S{H}(%s, %s)'%(c(['AB','PQ','CD']),c(['CF','CD','XY'])),lambda:r'(%s \leftrightarrow %s)(%s \to %s) = (%s \leftrightarrow %s)'%tuple(A() for _ in range(6)),lambda:r'z\bar{z} = x^{2} + y^{2} = |z|^{2}',lambda:r'\bar{z}^{-1} = |z|^{-2}z'])()+end()
def dots():
    D=lambda:c([r'\dot',r'\dot',r'\dot',r'\ddot',r'\dddot']); v=lambda:V(c('trbpandxuve')); dv=lambda:D()+'{'+v()+'}'; k=lambda:c([r'\kappa',r'\tau',r'\dot{\kappa}',r'\dot{\tau}',r'\lambda',r'\rho',r'\dot{\rho}',r'\mu',r'\dot{s}'])+' '
    q=c('trb'); t=lambda:c([dv,lambda:k()+v(),lambda:k()+v()+c([' + ',' - '])+k()+v(),lambda:v()+r' \xx '+dv(),lambda:dv()+r' \cdot '+v(),lambda:v()+r' \cdot '+dv(),lambda:c('mc')+dv()+r' + \dot{m}'+v(),lambda:r'\kappa^{%s}(\kappa\dot{\tau} - \dot{\kappa}\tau)'%c('235'),lambda:r'\tau^{%s} \frac{d}{ds} \left(\frac{\kappa}{\tau}\right)'%c('35'),lambda:r'(\dot{x}, \dot{y}, \dot{z})',lambda:r'\dot{x}\B{i} + \dot{y}\B{j} + \dot{z}\B{k}',lambda:r'\frac{d}{ds}(x\B{i} + y\B{j} + z\B{k})',lambda:r'\dot{u}^{2}(-a \cos u, -a \sin u, 0)',lambda:r'(\dot{x}^{2} + \dot{y}^{2} + \dot{z}^{2})^{\hf{1}{2}}',lambda:r'\frac{d'+v()+'}{d'+c('su')+'}',lambda:r'\frac{ds}{du}'+v(),lambda:r'\B{0}'])()
    return c([lambda:dv()+' = '+t(),lambda:t()+' = '+t(),lambda:r'[\dot{\B{%s}}\ \ddot{\B{%s}}\ \dddot{\B{%s}}] = '%(q,q,q)+t(),lambda:r'\frac{d}{ds}('+v()+c([r' \xx ',r' \cdot '])+v()+') = '+t()+' + '+t(),lambda:r',\quad '.join(dv()+' = '+t() for _ in range(c([2,3]))),lambda:r'\begin{aligned}\dot{\B{t}} &= \kappa\B{p}, \\ \dot{\B{p}} &= \tau\B{b} - \kappa\B{t}, \\ \dot{\B{b}} &= -\tau\B{p}\end{aligned}',lambda:'|'+dv()+r'| = '+k(),lambda:r'\lim \frac{|\Delta \B{r}|}{\Delta s} = \lim \left[\left(\frac{\Delta x}{\Delta s}\right)^{2} + \left(\frac{\Delta y}{\Delta s}\right)^{2}\right]^{\hf{1}{2}} = '+t()])()+end()
def tiny():
    h=lambda:c(['','-','-'])+half(); e=lambda:c([h,h,h,lambda:'-(k '+c('+-')+' '+half()+')',lambda:'k '+c('+-')+' '+half(),lambda:c(['\\theta','n'])+' - '+half()+c(['','\\pi'])])()
    b=lambda:c([r'\tau',r'\mu','c','x','2',r'|\kappa|','(f_{k}f_{k+1})','(f_{k-1}f_{k})',r'(\dot{x}^{2} + \dot{y}^{2} + \dot{z}^{2})','(1 + x^{2})',r'\left[\frac{1 + z_{1}^{2}}{h^{2}(u^{1})^{2} - 1}\right]',r'\left[1 + \left(\frac{dy}{dx}\right)^{2}\right]','[s(s - a)(s - b)(s - c)]','(ab)','(1 - \\epsilon^{2})','(a^{2} + b^{2})',r'\left(\frac{a}{b}\right)'])
    t=lambda:b()+'^{'+e()+'}'
    return c(['',var()+' = '])+c([t,t,lambda:t()+' '+t(),lambda:t()+r'\quad\text{and}\quad '+t()+t(),lambda:t()+' = '+t(),lambda:', '.join(half() for _ in range(c([3,5,8]))),lambda:c('DCS')+'_{'+half()+c('nm')+'}'+c(['','D_{n}']),lambda:'['+half()+' + '+half()+r'\sqrt{49 - 24\chi}]',lambda:half()+'('+num()+r' + \rt{%s}) = '%num()+c(['13.564\\dots','1.618\\dots'])])()+end()
def nmb():
    n=c(['1','1','2','3','4','5','6','7','8','9','10','12','14']); p=c([r'\B{%s.}'%n,r'\B{%s.}'%n,r'\B{%d.%d}'%(R.randint(1,22),R.randint(1,99))])
    return p+c([r'\ ',r'\quad ',r'\ \ '])+c([ten,tens2,misc,eq,vecalg,lst,tiny,hyp])()
def words():
    w=c(['all others are 0','m is the perpendicular bisector of','are either concurrent or parallel','is the midpoint of','lies on','where','if and only if','for all values of','n even','n odd','cofactor of','and','or','are perpendicular','is parallel to','sides satisfy the relation'])
    x=lambda:c([eq,ten,grp,one,tens2])().rstrip(',.;')
    return c([lambda:x()+r'\quad\text{%s}\quad '%w+x(),lambda:x()+r'\ \text{(%s)}'%w,lambda:x()+r'\quad \longleftrightarrow \quad '+var()+r'\text{ %s }'%w+var(),lambda:r'C_{2n}C_{n},\quad D_{n}D_{%sn}\ (n\text{ even}),\quad S_{4}A_{4}'%half()])()+end()
def bars():
    v=lambda:V(c('abcrutvnefgxp')); sp=lambda:c(['','',r'\,',r'\;']); n=lambda x:(lambda q:'|'+q+x+q+'|')(sp())
    m=lambda:c([lambda:n(v()),lambda:n(v()),lambda:n(sc(var())),lambda:n(v()+r' \xx '+v()),lambda:n('z'),lambda:n(r'\Delta '+v()),lambda:n('1 - \\epsilon^{2}'),lambda:n(expr(2,2))])()
    t=lambda:c([lambda:m()+' '+m()+c(['',r' \cos \theta',r' \sin \theta\ '+v()]),lambda:v()+r' \cdot '+v()+' '+m(),lambda:m()+'^{'+c(['2','2','-2','-1'])+'}',m,lambda:v()+r' \cdot '+v(),lambda:v()+r' \xx '+v(),lambda:r'\frac{'+m()+'}{'+c([r'\Delta s','ds',m()])+'}',lambda:num()+m()])()
    return c([lambda:t()+c([r',\quad ',r',\qquad '])+t(),lambda:t()+' = '+t(),lambda:t()+' = '+t()+r',\quad '+t()+' = '+t(),t,lambda:t()+c([' < ',' > ',r' \le '])+t()])()+end()
def brace():
    b=lambda:r'\binom{%s}{%s}'%(c(['m','r','n','r + 1','n - 1']),c(['0','1','2','n','n - 1','k'])); x=lambda:c([lambda:b()+c([' + ',' - '])+b(),lambda:'1 + '+b(),lambda:b()+' + '+b()+r' + \cdots + '+b(),lambda:r'\frac{%s}{%s}'%(expr(2,2),expr(2,1)),lambda:r'(\B{a} \xx \B{b}) + (\B{c} \xx \B{d})',lambda:expr(1,3)])()
    d=lambda:c([r'\left\{%s\right\}']*3+[r'\left[%s\right]',r'\left(%s\right)'])%x()
    return c(['',var()+' = ','f(n, m) = '])+c(['',r'\sum_{%s}^{%s} '%(c(['r = 0','n - 1','r = 1','1']),c(['m','m - 1','n',r'\infty'])),r'\sg_{%s}^{%s} '%(c(['r = 0','n - 1','r = 1','1']),c(['m','m - 1']))])+d()+c(['','^{2}','_{1}'])+c(['',' = '+d(),' = '+b()+' - '+b()+' = '+b(),' + '+d()])+end()
def uvw():
    p=lambda x:x+c(['','',"'",'_{1}','^{2}']); q=lambda a,b:'('+a+c([' + ',' - '])+b+')'
    t=lambda:c([lambda:q('x',p('u'))+q('x',p('u'))+' + '+q('y',p('v'))+q('y',p('v'))+' + '+q('z',p('w'))+q('z',p('w')),lambda:p('u')+p('v')+' + '+p('v')+p('w')+' + '+p('w')+p('u'),lambda:'2ux + 2vy + 2wz',lambda:r'\lambda\mu + \mu\nu + \nu\lambda',lambda:r'(\nu + 1)\mu',lambda:p('v'),lambda:'u^{\\alpha}v_{\\alpha}',lambda:r'\nu'])()
    return t()+rel()+c([t,num,lambda:'0'])()+end()
def dots2():
    d=lambda:c([r'\dot{u}',r'\dot{s}_{c}',r'\dot{\rho}',r'\dot{\psi}',r'\dot{\kappa}',r'\dot{\B{r}}',r'\dot{\B{n}}',r'\dot{\B{t}}',r'\dot{x}','u','s_{c}',r'\B{n}',r'\B{t}',r'\rho'])
    t=lambda:c([d,lambda:d()+d(),lambda:d()+' + '+d()+d()+' + '+d()+d(),lambda:d()+r'(-\cos u, -\sin u)',lambda:r'1/\rho',lambda:r'\frac{d}{ds}('+d()+' + '+d()+d()+')'])()
    return t()+' = '+t()+c(['',' = '+t(),r'\quad\text{and}\quad '+t()+' = '+t()])+end()
def small():
    n=lambda:str(c([R.randint(10,99),R.randint(10,19),R.randint(1,9),R.randint(100,99999)])); f=lambda:r'\hf{%s}{%s}'%(n(),c(['2','2','3','4','5','6',n()])); bi=lambda:c([r'\tbinom',r'\binom'])+'{%s}{%s}'%(c(['n - 1','n','k','m','n + 1','r','j + k']),c(['2','j','k','1','3','r'])); inf=lambda:c('DCSTP')+r'_{\infty}'
    e=lambda:'e^{'+c([half()+r'\pi i',r'\theta i',r'-\theta i',r'\pi i',r'2\pi i/n','i\\theta'])+'}'; b=lambda:r'\bar{%s}'%c('OzaABPwO')
    t=lambda:c([f,f,bi,bi,inf,e,e,b,lambda:r'P_{0}P_{1}P_{2}\dots',lambda:r'\frac{%s + %s}{2}'%(e(),e()),lambda:r't^{k+j}'])()
    return c([lambda:t(),lambda:t()+' + '+num()+' - 1 = '+t(),lambda:t()+c([' + ',' - '])+num(),lambda:r'\sum_{k = 0}^{\infty} \sum_{j = 0}^{k} '+bi()+'t^{k+j}',lambda:t()+' = '+t(),lambda:t()+', '+t(),lambda:'('+var()+c([' + ',' - '])+num()+'i)^{'+half()+'} = '+num()+'^{'+half()+r'}(\cos '+half()+r'\alpha + i\sin '+half()+r'\alpha)'])()+end()
def ineq():
    r=lambda:c([r' \ge ',r' \le ',r' \ge ',r' \le ',' > ',' < ']); w=lambda:'O'+c('ABCPQR'); t=lambda:c([lambda:w()+' + '+w()+' + '+w(),lambda:num()+'('+w()+' + '+w()+')',lambda:w()+'('+'P_{1}P + PP_{2})/'+c('RPQ')+c('QRP'),lambda:expr(1,2),num,lambda:half()+'n',lambda:r'\chi',lambda:w()+r' \times '+w()])()
    return t()+r()+t()+c(['',r()+t(),' + '+t()])+end()
def block():
    q=lambda:'('+c('sabx')+c([' - ',' + '])+c('abcy')+')'; pr=lambda:c(['s','','2','a'])+q()+q()+c(['','',q()])
    l=lambda:c([lambda:pr()+' + '+pr()+' + '+pr(),lambda:' + '.join(r'\frac{\Delta^{2}}{s - %s}'%x for x in 'abc')+r' - \frac{\Delta^{2}}{s}',lambda:'abc',lambda:r'\Delta(r_{a} + r_{b} + r_{c} - r)',lambda:expr(1,3)])
    n=c([3,4,4,5,5,6]); a=c([r'4\Delta R',var(),'J^{2}',r'f(3, m)'])+' &= '+l()()
    for _ in range(n-1): a+=r' \\ '+c(['&= ','&= ',r'&\ge ',r'&\qquad\qquad - ',r'&\qquad\qquad\qquad + '])+l()()
    return r'\begin{aligned}'+a+end()+r'\end{aligned}'
def school():
    x=lambda:c('xyabcntmrsuvkhpq'); nn=lambda:c([num(),num(),x(),x()+'^{2}']); lq=lambda:c([r' \leqq ',r' \geqq ',r' \leqq ',r' \geqq ',r' \le ',' < ',' > ']); f=lambda:r'\frac{%s}{%s}'%(c([nn,lambda:expr(2,2)])(),c([nn,lambda:expr(2,1)])()); M=lambda:dt(lambda i,j:c([x,x,lambda:c('0123')])(),2,2)
    a=lambda:c([nn,f,f,lambda:'('+c(['-',''])+nn()+')',lambda:c('fgdFGT')+'('+x()+')',lambda:'d(%s, %s)'%(c('PQMO'),c('PQMO')),lambda:nn()+x()])()
    return c([lambda:a()+lq()+a()+c(['',lq()+a()]),lambda:a()+c([' + ',' - ',r' \cdot '])+a()+' = '+a()+c(['',' = '+a()]),lambda:c('xyfgh')+c(['','(t)','(x)'])+' = '+a()+c([' + ',' - '])+a(),lambda:'(-1)(-1) = 1',lambda:nn()+' = '+nn()+' + '+x(),lambda:r'%s = \frac{%s}{%s}'%(x(),M(),M())+c(['',r'\qquad '+r'%s = \frac{%s}{%s}'%(x(),M(),M())]),lambda:'D(%s, %s) = 0'%(c('ABC'),c('ABC')),lambda:a()+r'\quad\text{%s}\quad '%c(['and','or','if and only if'])+a()+' = '+a(),lambda:a()+r'\text{ %s}'%c(['qt','mi','hr','ft','cm']),lambda:'(%s, %s) \\mapsto (%s, %s)'%(x(),x(),a(),a()),lambda:'%s \\circ %s = %s'%(c('FGTR'),c('FGTR'),c('FGHI'))])()+end()
def lst():
    return c([lambda:var()+c([' + '+var(),''])+c([r' \equiv ',' = '])+', '.join(R.sample(['0','1','1','2','3','4','5','7','9','l','10'],c([2,3,4])))+c(['',r'\text{ or }'+num()])+c(['',r'\quad(\text{mod }'+num()+')']),lambda:r',\quad '.join(sc(var(),1)+' = '+c(['0','1','l','2',sc(var(),.6),num()]) for _ in range(c([2,3,4]))),lambda:'('+', '.join(c(['0','1','1','x','y','z','l',sc(var(),.6)]) for _ in range(c([2,3,3])))+')'+c(['',' = ('+', '.join(c(['0','1','l']) for _ in range(3))+')'])])()+end()
def seg():
    P=lambda:c('ABCDEFGHKLMNOPQRSTUVWXYZ')+c(["","","","'","_{1}","_{2}","_{3}"])
    W=lambda:''.join(P() for _ in range(c([2,2,3])))
    return c([lambda:r'\frac{%s}{%s} = \frac{%s}{%s}'%(W(),W(),W(),W())+c(['',r' = \frac{%s}{%s}'%(W(),W())]),lambda:W()+c([r' \cdot ',''])+W()+' = '+W()+c([r' \cdot '+W(),'^{2}','']),lambda:W()+r' \to '+W()+c(['',r'\quad\text{and}\quad '+W()+r' \to '+W()]),lambda:r'\angle '+W()+' = '+num()+r'^{\circ}'+c([' + ',' - '])+half()+c('ABC'),lambda:r',\quad '.join(W()+' = '+sc(c('pxl'),1) for _ in range(c([2,3,4,6]))),lambda:r'\overline{%s} = %s + %s'%(W(),P(),W()),lambda:r'\overrightarrow{%s} = %s'%(W(),c([V(),V('n'),V('t')+r' = \Sigma a^{i}\B{r}_{i} = (a^{1},a^{2},0)'])),lambda:c('PQAB')+r'^{\S{%s}}'%c(up)+c([' = ',r'\to '])+c('PQ')+r'^{\S{%s}}'%c('TRHGSU'),lambda:r'\S{%s}\S{%s} = \S{%s}\S{%s}'%tuple(c('HTRGSUABC') for _ in range(4)),lambda:r'\S{%s} = \S{R}_{%s}\S{%s} = \S{%s}\S{R}_{%s}'%(c('GHT'),c('123'),c('RT'),c('RT'),c('123'))])()+end()
def ten():
    a,b,d=R.sample([r'\alpha',r'\beta',r'\gamma',r'\lambda','i','j','k'],3); g=c('gGabh'); S=r'\Sigma'
    return c([lambda:f'{S} {g}_{{{a}{d}}} {g}^{{{a}{b}}} = \\delta_{{{d}}}^{{{b}}}'.replace('}\\','} \\'),lambda:f'{c("uvab")}_{{{a}}} = {V()} \\cdot \\B{{r}}_{{{a}}} = {V()} \\cdot {S} {g}_{{{a} {b}}} \\B{{r}}^{{{b}}} = {S} {g}_{{{a} {b}}} u^{{{b}}}',lambda:f'ds^{{2}} = d\\B{{r}} \\cdot d\\B{{r}} = {S} \\B{{r}}_{{i}} du^{{i}} \\cdot {S} \\B{{r}}_{{j}} du^{{j}} = {S}{S} {g}_{{ij}} du^{{i}} du^{{j}}',lambda:f'|{V()}|^{{2}} = {S}{S} {g}_{{{a} {b}}} u^{{{a}}} u^{{{b}}} = {S}{S} {g}^{{{a} {b}}} u_{{{a}}} u_{{{b}}}',lambda:f'{g}^{{{a} {b}}} = (\\text{{cofactor of }}{g}_{{{a} {b}}}\\text{{ in }}{c(["G","g"])})/{c(["G","g"])}',lambda:f'\\Gamma_{{{a} {b}}}^{{{d}}} = {S} {g}^{{{d} {b}}} \\B{{r}}_{{{a} {b}}} \\cdot \\B{{r}}_{{{d}}}',lambda:f'\\epsilon^{{{a} {b} {d}}} = \\epsilon_{{{a} {b} {d}}} = {half()}({b} - {d})({d} - {a})({a} - {b})',lambda:f'\\B{{t}} = {S} a_{{{a}}} \\B{{r}}^{{{a}}} = {S} a^{{{a}}} \\B{{r}}_{{{a}}}',lambda:f'\\B{{{c("uvwt")}}} = {S} u^{{{a}}} \\B{{r}}_{{{a}}} = {S} u_{{{a}}} \\B{{r}}^{{{a}}}\\quad\\text{{and}}\\quad \\B{{{c("uvwt")}}} = {S} v^{{{b}}} \\B{{r}}_{{{b}}}'])()+end()
def mat():
    n=c([2,3,3]);m=c([n,n,3]); e=c(['vmatrix','vmatrix','Vmatrix','pmatrix','bmatrix']); k=c('agxyb'); q=R.random()
    cell=lambda i,j:(f'{k}_{{{i}{j}}}' if q<.4 else f'{"abcxyz"[j-1]}_{{{i}}}' if q<.8 else c(['0','1','-1',var(),num()]))
    return c(['',var()+' = '])+r'\begin{%s}'%e+r' \\ '.join(' & '.join(cell(i,j) for j in range(1,m+1)) for i in range(1,n+1))+r'\end{%s}'%e+c(['',' = 0',' = '+expr(1,2),r' = \Sigma\Sigma \epsilon^{ij} g_{1i}g_{2j}'])+end()
def cal(): return c([lambda:r'\int '+term(1)+r'\,d'+var(),lambda:r'\iint '+term(1)+r'\,du^{1}\,du^{2}',lambda:r'\frac{d'+var()+'}{d'+var()+'} = '+expr(1,2),lambda:r'\frac{\partial '+var()+r'}{\partial '+sc(var(),.7)+'} = '+expr(1,2),lambda:r'\iint |\B{r}_{1}\,du^{1} \xx \B{r}_{2}\,du^{2}| = \iint \rt{g}\,du^{1}\,du^{2}',lambda:r'e^{'+c(['i\\theta','-x^{2}','ix','t','-t'])+'} = '+expr(1,2)])()+end()
def eq(): return expr()+rel()+expr()+c(['',rel()+expr(1)])+c(['','',r',\quad '+expr(1,2)+' = '+expr(1,2)])+end()
def one(): return c([lambda:sc(var(),1),lambda:sc(V(),.8),lambda:var()+' = '+num(),lambda:'('+var()+', '+var()+')',lambda:pr(var())+pr(var()),lambda:half()+var(),lambda:expr(1,2),lambda:r'\S{%s}'%c(up)+c(['','_{%s}'%sm()]),lambda:V()+' = '+V(),lambda:sc(V(),1)+' '+sc(V(),1)])()
def multi():
    k=c([2,2,3,4]); f=c([eq,vec,ten,bigp,eq]); rows=[]
    first=c([lambda:var(),lambda:vt(),lambda:sc(var(),1),lambda:V()+r' \cdot '+V()])()
    if R.random()<.7: rows=[first+' &= '+c([expr,vt,lambda:vt()+' + '+vt()])()]+['&= '+c([expr,vt,lambda:expr(1,4),lambda:vt()+' - '+vt()])() for _ in range(k-1)]
    else: rows=[V()+r' \cdot '+V()+' &= '+vt()+' = '+vt()+',' for _ in range(k)]
    return r'\begin{aligned}'+r' \\ '.join(rows)+end()+r'\end{aligned}'
KIND=[(eq,14),(vec,17),(ijk,3),(hpow,10),(bigp,8),(cont,5),(lst,6),(seg,9),(ten,9),(mat,4),(cal,4),(one,7),(multi,7),(cont2,6),(long,9),(cols,4),(gath,4),(bmulti,5),(grp,10),(proj,9),(vecalg,13),(hyp,9),(integ,8),(roots,6),(summ,10),(tens2,12),(misc,14),(dots,12),(tiny,12),(nmb,8),(words,5),(bars,9),(brace,9),(uvw,9),(dots2,8),(small,16),(ineq,8),(block,10),(school,(40 if os.environ.get('HEAVY') else 8))]
def make(): f=R.choices([k for k,_ in KIND],[w for _,w in KIND])[0]; return f()
MAC={r'\\SS(?![A-Za-z])':r'\\S',r'\\tbinom':r'\\binom',r'\\U\{':r'\\mathrm{',r'\\sg':r'\\sum',r'\\PJ':r'\\barwedge',r'\\PS':r'\\doublebarwedge',r'\\PO\{([^{}]*(?:\{[^{}]*\})?[^{}]*)\}':r'\\overset{\1}{\\doublebarwedge}',r'\\Big/':r'/',r'\\B\{':r'\\mathbf{',r'\\S\{':r'\\mathrm{',r'\\hf\{':r'\\frac{',r'\\rt\{':r'\\sqrt{',r'\\xx':r'\\times'}
def label(s):
    for a,b in MAC.items(): s=re.sub(a,b,s)
    s=re.sub(r'\\text\{([^{}]*)\}',lambda m:r'\mathrm{'+re.sub(r'(?<=\S) +(?=\S)','~',m[1])+'}',s); s=s.replace(r'\text{',r'\mathrm{').replace(r'\overline{',r'\bar{'); s=re.sub(r'(?<!\\)(\\\\)|\\ |\\,|\\;',lambda m:m[1] or ' ',s); s=re.sub(r"('+)",lambda m:'^{'+r'\prime'*0+' '.join([r'\prime']*len(m[1]))+'}',s)
    t=re.findall(r'\\begin\{\w+\}|\\end\{\w+\}|\\[A-Za-z]+|\\.|[^\s]',s); out=[]
    k=0
    while k<len(t):
        x=t[k]
        if x==r'\mathrm' and k+1<len(t) and t[k+1]=='{': pass
        out.append(x); k+=1
    r=' '.join(out).replace(r'\begin{aligned}',r'\begin{aligned}').replace('\\{ ','\\{ ')
    r=re.sub(r"\^ \{ ([^{}]*) \} \^ \{ (\\prime[^{}]*)\}",r"^ { \2 \1 }",r); return r
if __name__=='__main__':
    R.seed(4); from canon import canon
    for f,_ in KIND:
        for _ in range(2): s=f(); print(f.__name__,'|',s,'\n     ',label(s)[:200]); canon(label(s))
