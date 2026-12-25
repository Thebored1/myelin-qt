"""Public formulas (im2latex-100k, CC0) in the reader's own spelling, so that it does not forget general mathematics."""
import re,os
L=os.path.expanduser(os.environ.get('FORMULA_LAB','~/formula-lab'))+'/'
SKIP=re.compile(r'\\(hbox|vbox|mbox|raise|lower|kern|hspace|vspace|hskip|special|label|ref|cite|begin|end|footnote|def|input|unitlength|put|line|picture|overbrace|underbrace|stackrel|scriptstyle|textstyle|displaystyle|scriptscriptstyle|mathop|atop|choose|over|Bbb|bm|vphantom|phantom|smash|setlength|ensuremath|protect|small|large|Large|tiny|footnotesize|normalsize|sc|sl|tt|em|sf|it|mit|oldstyle|not|slash|strut|null|crcr|cr|fbox|framebox|parbox|makebox|verb|textcircled|circle|symbol|big|Big|bigg|Bigg|bigl|bigr|Bigl|Bigr|biggl|biggr|Biggl|Biggr)(?![A-Za-z])')
def fix(s):
    if len(s)>330 or SKIP.search(s) or '#' in s or '&' in s or '\\\\' in s: return None
    s=re.sub(r'\\(quad|qquad|,|;|:|!| )',' ',s).replace('~',' ')
    for a,b in(('bf','mathbf'),('cal','mathcal'),('rm','mathrm')): s=re.sub(r'\{\s*\\'+a+r'(?![a-z])\s*([^{}\\]*|\\[A-Za-z]+\s*)\}',lambda m:'\\'+b+' { '+m[1].strip()+' }',s)
    if re.search(r'\\(bf|cal|rm)(?![a-z])',s): return None
    s=re.sub(r'\\operatorname\s*\*?\s*\{([^{}]*)\}',lambda m:r'\mathrm { '+m[1].strip()+' }',s); s=re.sub(r'\\(?:prime)\b',r'\\prime',s); s=re.sub(r'\s+',' ',s).strip()
    s=re.sub(r'(\\frac) ([0-9A-Za-z]) ([0-9A-Za-z])(?= |$)',r'\1 { \2 } { \3 }',s); s=re.sub(r"([_^]) ([^{\s\\]|\\[A-Za-z]+)(?= |$)",r'\1 { \2 }',s)
    s=re.sub(r'\\(tilde|bar|hat|vec|dot|ddot|widetilde|widehat|overline|check|breve|acute|grave) (\\math[a-z]+ \{[^{}]*\}|\\[A-Za-z]+|[A-Za-z0-9])(?= |$)',r'\\\1 { \2 }',s)
    d=0
    for ch in s.replace('\\{','').replace('\\}',''):
        d+=(ch=='{')-(ch=='}')
        if d<0: return None
    if d or not s or re.search(r'\\[A-Za-z]+ \}|\\left(?! ?[(\[|.\\/<])|\\(sp|sb|hfill|hss|cdotp|mathbin|mathrel|mathop)(?![a-z])',s) and re.search(r'\\(left|right|frac|sqrt|tilde|bar|hat|vec|sp|sb|hfill|hss|mathbin|mathrel) \}|\\(sp|sb|hfill|hss|mathbin|mathrel)(?![a-z])',s): return None
    if s.count('\\left')!=s.count('\\right')-len(re.findall(r'\\rightarrow',s)): return None
    return s
def load():
    out=[]
    for l in open(L+'data/im2/formulas.txt'):
        f=fix(l.rstrip('\n'))
        if f: out.append(f)
    return out
if __name__=='__main__':
    P=load(); print(len(P)); import random; [print(x[:140]) for x in random.sample(P,8)]
