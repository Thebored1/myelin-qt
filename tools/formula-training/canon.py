"""Canonical form of a formula: same mathematics <=> same string. Bold, scripts, brackets and signs count; spacing, sizing, alignment, upright/italic and final punctuation do not."""
import re
DROP=set(r'\, \; \: \! \  ~ \quad \qquad \hfill \enspace \thinspace \left \right \big \Big \bigg \Bigg \bigl \bigr \Bigl \Bigr \biggl \biggr \Biggl \Biggr \middle \displaystyle \textstyle \scriptstyle \scriptscriptstyle & \nonumber \notag \/ \limits \nolimits \rm \it \tt \sf \sc \up \cal \tiny \small \normalsize \large \mathstrut \strut \null \relax \protect \nobreak \ensuremath \noindent \mathsurround \upshape \itshape'.split(' '))|{'\\ '}
SYN={r'\longleftrightarrow':r'\leftrightarrow',r'\rightarrow':r'\to',r'\longrightarrow':r'\to',r'\leqslant':r'\le',r'\leq':r'\le',r'\geqslant':r'\ge',r'\geq':r'\ge',r'\varepsilon':r'\epsilon',r'\neq':r'\ne',r'\cdotp':r'\cdot',r'\ldots':r'\dots',r'\cdots':r'\dots',r'\vert':'|',r'\mid':'|',r'\lvert':'|',r'\rvert':'|',r'\lbrace':r'\{',r'\rbrace':r'\}',r'\lbrack':'[',r'\rbrack':']',r'\lparen':'(',r'\rparen':')',r'\sum':r'\Sigma',r'\varphi':r'\phi',r'\colon':':',r'\slash':'/',r'\iff':r'\Leftrightarrow',r'\land':r'\wedge',r'\lor':r'\vee',r'\smallint':r'\int',r'\varsigma':r'\sigma',r'\ast':'*',r'\bmod':'mod',r'\star':'*',r'\sim':r'\sim',r'\prod':r'\Pi',r'\overrightarrow':r'\vec',r'\overline':r'\bar',r'\widetilde':r'\tilde',r'\widehat':r'\hat',r'\dfrac':r'\frac',r'\tfrac':r'\frac',r'\cfrac':r'\frac',r'\bullet':r'\bullet'}
FAMILY=set(r'\mathrm \operatorname \textrm \text \mathit \textit \mathtt \texttt \mathsf \textsf \textsc \mathnormal \textup \mbox \hbox \smash \mathop \mathbin \mathrel \mathord \mathopen \mathclose \mathcal \mathscr \boxed \underbrace'.split())-{r'\mathcal',r'\underbrace'}
BOLD=set(r'\mathbf \boldsymbol \bm \pmb \textbf \mathbfit \mathbfsf'.split())
FUNC=set(r'\sin \cos \tan \cot \sec \csc \sinh \cosh \tanh \coth \arcsin \arccos \arctan \log \ln \exp \lim \max \min \det \deg \sup \inf \gcd \mod \arg \dim \ker'.split())
ARGS={r'\frac':2,r'\binom':2,r'\stackrel':2,r'\overset':2,r'\underset':2,r'\sqrt':1,r'\bar':1,r'\vec':1,r'\hat':1,r'\tilde':1,r'\dot':1,r'\ddot':1,r'\underline':1,r'\mathcal':1,r'\mathbb':1,r'\mathfrak':1}
def tok(s): return re.findall(r'\\[A-Za-z]+|\\.|[^\s]',s.replace('\\operatorname*','\\operatorname'))
def canon(s):
    for k,(a,b) in {'pmatrix':('(',')'),'bmatrix':('[',']'),'vmatrix':('|','|'),'Vmatrix':(r'\|',r'\|')}.items(): s=re.sub(r'\\begin\s*\{\s*'+k+r'\s*\}',lambda m:' '+a+' ',s); s=re.sub(r'\\end\s*\{\s*'+k+r'\s*\}',lambda m:' '+b+' ',s)
    s=re.sub(r'\\(begin|end)\s*\{\s*([a-zA-Z ]+\*?)\s*\}(\s*\{[lcr| @{}]*\})?',' ',s.replace('\t',' '))
    s=re.sub(r'\\(hspace|vspace|phantom|hphantom|vphantom|kern|mkern)\*?\s*\{[^{}]*\}',' ',s); s=re.sub(r'\\not\s*=',r'\\ne ',s)
    s=re.sub(r'\\pmod\s*\{([^{}]*)\}',r'( mod \1 )',s); s=re.sub(r'\\tag\*?\s*\{[^{}]*\}',' ',s)
    s=s.replace("''","^{\\prime\\prime}"); s=re.sub(r"'",r"^{\\prime}",s)
    t=tok(s); i=0
    def seq(end,bold):
        nonlocal i; out=[]
        while i<len(t):
            x=t[i]
            if x=='}':
                if end: i+=1; return out
                i+=1; continue
            i+=1
            if x in(r'\bf',r'\boldmath'): bold=True; continue
            if x in DROP: 
                if x==r'\rm': bold=False
                continue
            if x==r'\\': 
                continue
            x=SYN.get(x,x)
            if x=='{': out+=seq(True,bold); continue
            if x in FAMILY: out+=arg(False); continue
            if x in BOLD: out+=arg(True); continue
            if x in FUNC: out+=[('a',c) for c in x[1:]]; continue
            if x in('^','_'):
                a=arg(bold)
                if out and out[-1][0]=='s': b=out.pop()
                else: b=('s',out.pop() if out else ('a','∅'),[],[],0)
                sub,sup,pr=list(b[2]),list(b[3]),b[4]
                if x=='_': sub+=a
                else:
                    pr+=sum(1 for q in a if q==('a',r'\prime')); sup+=[q for q in a if q!=('a',r'\prime')]
                out.append(('s',b[1],sub,sup,pr)); continue
            if x==r'\surd':
                # a root sign without its bar covers the next symbol
                a=arg(bold) if i<len(t) else []; out.append(('f',r'\sqrt',[a])); continue
            if x in ARGS:
                if x==r'\sqrt' and i<len(t) and t[i]=='[': 
                    j=t.index(']',i) if ']' in t[i:] else i; i=j+1
                out.append(('f',x,[arg(bold) for _ in range(ARGS[x])])); continue
            if x==r'\|' or x==r'\parallel' or x==r'\Vert' or x in(r'\lVert',r'\rVert'): out+=[('a','|'),('a','|')]; continue
            if bold and (x.isalpha() or (x[0]=='\\' and x[1:].isalpha() and x not in(r'\times',r'\cdot',r'\Sigma',r'\epsilon',r'\int',r'\to',r'\le',r'\ge',r'\ne',r'\partial',r'\prime'))): x='𝐛'+x
            out.append(('a',x))
        return out
    def arg(bold):
        nonlocal i
        while i<len(t) and t[i] in DROP: i+=1
        if i>=len(t): return []
        if t[i]=='{': i+=1; return seq(True,bold)
        # one token (possibly a command with its own arguments)
        x=t[i]
        if x in FAMILY|BOLD or SYN.get(x,x) in ARGS or x in FUNC or x==r'\surd':
            j=i; k=1; save=len(t)
            one=[]; # parse exactly one item
            i+=1
            if x in FAMILY: return arg(False)
            if x in BOLD: return arg(True)
            if x in FUNC: return [('a',c) for c in x[1:]]
            y=SYN.get(x,x)
            if y==r'\surd': return [('f',r'\sqrt',[arg(bold)])]
            return [('f',y,[arg(bold) for _ in range(ARGS[y])])]
        i+=1; y=SYN.get(x,x)
        if y=='}' : return []
        return [('a',('𝐛'+y) if bold and y.isalpha() else y)]
    def show(l):
        r=[]
        for n in l:
            if n[0]=='a': r.append(n[1])
            elif n[0]=='f': r.append(n[1]+''.join('{'+show(a)+'}' for a in n[2]))
            else: r.append(show([n[1]])+"'"*n[4]+('_{'+show(n[2])+'}' if n[2] else '')+('^{'+show(n[3])+'}' if n[3] else ''))
        return ' '.join(r)
    r=show(seq(False,False)); r=re.sub(r'(\d) (?=\d)',r'\1',r); r=re.sub(r'\. \. \.( \.)?',r'\\dots',r); r=re.sub(r'(\\dots ?)+',r'\\dots ',r).strip()
    r=re.sub(r'( ?[.,;:])+$','',r).strip(); r=re.sub(r'\\dots$','\\\\dots',r)
    return r
if __name__=='__main__':
    P=[(r'\mathbf{r_{1}}du^{1}',r'{\bf r}_{1}\,d u^1.'),(r'\varepsilon_{1}{}^{2}',r'\epsilon_1^2'),(r'\sqrt { g } K',r'\surd g K'),(r"A'B'",r'A^{\prime}B^{\prime}'),(r'||g||',r'\| g \|'),(r'\frac12 a',r'{\frac{1}{2}}a'),(r'\sin A',r'\operatorname{sin} A'),(r'g_{\alpha}^{\beta}',r'g^\beta_\alpha'),(r'\left|\begin{array}{cc}a&b\\c&d\end{array}\right|',r'\begin{vmatrix}a&b\\c&d\end{vmatrix}')]
    for a,b in P: print(canon(a)==canon(b) or (canon(a),canon(b)),canon(a))
    N=[(r'\mathbf r',r'r'),(r'a^2',r'a_2'),(r'A^{\prime}',r'A'),(r'\frac{1}{1+1}',r'\frac{1}{1+}'),(r'(a)',r'|a|')]
    print([canon(a)!=canon(b) for a,b in N])
