"""TeX -> scan-like crops. One formula per page; a page whose line raised an error is dropped."""
import subprocess,re,os,sys,random,io,json,tempfile,shutil
import numpy as np
from PIL import Image,ImageFilter,ImageDraw
L=os.path.expanduser(os.environ.get('FORMULA_LAB','~/formula-lab'))+'/'; TEX=L+'tex/tectonic'
FONTS=[r'\usepackage{fouriernc}',r'\usepackage{newtxtext}\usepackage{newtxmath}',r'\usepackage{mathptmx}',r'\usepackage{stix2}',r'\usepackage[T1]{fontenc}\usepackage{tgtermes}\usepackage[varg]{newtxmath}']
HEAVY=bool(os.environ.get('HEAVY'))
def doc(items,rng):
    f=rng.choices(FONTS,[(6 if HEAVY else 1.2),5,3,3,2])[0]; v=rng.choice(['FutA','FutA','FutA','FutB','FutB','FutC','FutD','FutD','VecA','VecB','VecC']); sq=rng.random()
    root=r'\newcommand{\rt}[1]{\surd #1}' if sq<.7 else r'\newcommand{\rt}[1]{\sqrt{#1}}'
    x=rng.choice([r'\mathbin{\text{\vf ×}}',r'\mathbin{\text{\vf ×}}',r'\times',r'\boldsymbol{\times}'])
    b=r'\text{\vf #1}' if rng.random()<.8 else r'\mathbf{#1}'
    fr=rng.choice([r'\tfrac{#1}{#2}']*4+[r'\frac{#1}{#2}'])
    pw=rng.uniform(3.2,6.2); sp=rng.choice(['',r'\,',r'\;'])
    mu=rng.choice([(4,5,6),(5,6,7),(6,7,8),(3,4,5)])
    h=[r'\documentclass[10pt]{article}',r'\usepackage{amsmath,amssymb}',f,r'\usepackage{fontspec}'if 0 else '',r'\font\vfa="[%sfonts/%s.ttf]" at 10pt\font\vfb="[%sfonts/%s.ttf]" at 7.4pt\font\vfc="[%sfonts/%s.ttf]" at 5.6pt'%(L,v,L,v,L,v),
       r'\font\sfa="[%sfonts/SansA.ttf]" at 9.6pt\font\sfb="[%sfonts/SansA.ttf]" at 6.8pt\font\sfc="[%sfonts/SansA.ttf]" at 5.2pt'%(L,L,L),
       r'\newcommand{\B}[1]{'+(r'\mathord{\mathchoice{\hbox{\vfa #1}}{\hbox{\vfa #1}}{\hbox{\vfb #1}}{\hbox{\vfc #1}}}' if 'vf' in b else b)+'}',
       r'\newcommand{\S@}[1]{}'if 0 else '',r'\renewcommand{\S}[1]{\mathord{\mathchoice{\hbox{\sfa #1}}{\hbox{\sfa #1}}{\hbox{\sfb #1}}{\hbox{\sfc #1}}}}',
       r'\let\WS'+rng.choice([r'\scriptstyle',r'\textstyle'])+r'\newcommand{\U}[1]{\mathrm{#1}}\newcommand{\sg}{\mathop{\Sigma}\limits}\newcommand{\PJ}{\mathrel{\lower%.1fpt\vbox{\offinterlineskip\ialign{\hfil##\hfil\cr\vrule width%.1fpt height.45pt\cr\noalign{\kern%.1fpt}$\WS\wedge$\cr}}}}'%(rng.uniform(2.5,5),rng.uniform(4.5,8),rng.uniform(.6,2)),
       r'\newcommand{\PB}{\lower%.1fpt\vbox{\offinterlineskip\ialign{\hfil##\hfil\cr\vrule width%.1fpt height.45pt\cr\noalign{\kern%.1fpt}\vrule width%.1fpt height.45pt\cr\noalign{\kern%.1fpt}$\WS\wedge$\cr}}}\newcommand{\PS}{\mathrel{\PB}}\newcommand{\PO}[1]{\mathrel{\mathop{\PB}\limits^{%s #1}}}'%((lambda w:(rng.uniform(2.5,5),w,rng.uniform(1.2,2),w,rng.uniform(.6,2)))(rng.uniform(5,8.5))+(rng.choice([r'\scriptstyle',r'\textstyle',r'\textstyle']),)),
       r'\newcommand{\hf}[2]{\mathchoice{%s}{%s}{\raisebox{%.1fpt}{\scalebox{%.2f}{$\scriptstyle\frac{#1}{#2}$}}}{\scalebox{%.2f}{$\scriptstyle\frac{#1}{#2}$}}}'%(fr,fr,rng.uniform(-.3,1.2),rng.uniform(.62,1.0),rng.uniform(.55,.8)),root,r'\newcommand{\xx}{%s}'%((r'\mathbin{\vcenter{\hbox{\scalebox{%.2f}{\vfa ×}}}}'%rng.uniform(.95,1.45) if rng.random()<.75 else r'\mathbin{\vcenter{\hbox{\scalebox{%.2f}[%.2f]{\sfa ×}}}}'%(rng.uniform(1,1.5),rng.uniform(1,1.4))) if 'vf' in x else x),
       r'\usepackage{graphicx}\newdimen\Hh\newcommand{\LP}[1]{\setbox0\hbox{$\displaystyle #1$}\Hh=\dimexpr\ht0+\dp0+%.1fpt\relax\mathopen{\hbox{\raise-\dimexpr\dp0+1pt\relax\hbox{\resizebox{%.1fpt}{\Hh}{(}}}}%s#1%s\mathclose{\hbox{\raise-\dimexpr\dp0+1pt\relax\hbox{\resizebox{%.1fpt}{\Hh}{)}}}}}'%(rng.uniform(1,4),pw,sp,sp,pw),
       ''.join(r'\newcommand{\%s}[1]{\begingroup\setbox0\hbox{$\displaystyle #1$}\Hh=\dimexpr\ht0+\dp0+%.1fpt\relax\mathopen{\hbox{\raise-\dimexpr\dp0+1pt\relax\hbox{\resizebox{%.1fpt}{\Hh}{%s}}}}%s#1%s\mathclose{\hbox{\raise-\dimexpr\dp0+1pt\relax\hbox{\resizebox{%.1fpt}{\Hh}{%s}}}}\endgroup}'%(nm,rng.uniform(1,4),w,l,sp,sp,w,q) for nm,l,q,w in(('LK','[',']',rng.uniform(3,5.5)),('LC',r'\{',r'\}',rng.uniform(4,6.5)))),
       r'\newcommand{\TS}[1]{\raisebox{%.1fpt}[\dimexpr\height-%.1fpt\relax]{$\displaystyle\sqrt{#1}$}}'%((lambda z:(z,z))(rng.uniform(.8,2))),
       r'\newcommand{\oldone}{\mathchoice{\hbox{\scalebox{.95}[.7]{I}}}{\hbox{\scalebox{.95}[.7]{I}}}{\hbox{\scalebox{.72}[.55]{I}}}{\hbox{\scalebox{.6}[.45]{I}}}}{\catcode`1=13 \gdef1{\oldone}}'+(r'\AtBeginDocument{\mathcode`1="8000 }' if rng.random()<.2 else ''),
       r'\providecommand{\Bbb}[1]{\mathbb{#1}}\let\bm\boldsymbol',r'\thinmuskip=%dmu\medmuskip=%dmu\thickmuskip=%dmu'%mu,
       r'\newbox\fb\newcommand{\F}[1]{\setbox\fb\hbox{\kern4pt$\displaystyle #1$\kern4pt}\ifdim\wd\fb>700pt\setbox\fb\hbox{\kern4pt x}\fi\pdfpagewidth=\wd\fb\pdfpageheight=\dimexpr\ht\fb+\dp\fb+8pt\relax\hoffset=-1in\voffset=-1in\shipout\vbox{\kern4pt\box\fb}}',r'\begin{document}\pagestyle{empty}']
    gap=rng.choice([0,0,0,2,4,6]); h=[re.sub(r'(\\mathclose\{\\hbox\{\\raise-\\dimexpr\\dp0\+1pt\\relax\\hbox\{\\resizebox\{[\d.]+pt\}\{\\Hh\}\{(?:\)|\]|\\\})\}\})',lambda m:m[1]+r'\kern%dpt'%gap,x) for x in h]
    H='\n'.join(x for x in h if x); return H+'\n'+'\n'.join(r'\F{%s}'%loose(s,rng) for s in items)+'\n\\end{document}\n',H.count('\n')+2
c3=lambda r:r.choice([r'\ +\ ',r'\;+\;',r'\;+',r'\ +\,'])
def stretch(s):
    "Matched \\left..\\right pairs become hand-set tall delimiters, as in old books."
    out='';st=[];k=0
    for m in re.finditer(r'\\(left|right)(?![a-z])\s*(\\[{}|]|\\[a-z]+|.)',s):
        out+=s[k:m.start()]; k=m.end()
        if m[1]=='left':
            st.append(m[2])
            if m[2] not in('(','[',r'\{'): return s
            out+={'(':r'\LP{',  '[':r'\LK{', r'\{':r'\LC{'}[m[2]]
        else:
            if not st or {'(':')','[':']',r'\{':r'\}'}[st.pop()]!=m[2]: return s
            out+='}'
    return s if st else out+s[k:]
def loose(s,rng):
    "The book spaces its lines by hand: open the gaps at random, without touching the label."
    if rng.random()<.45:
        g=lambda:rng.choice(['','',r'\,',r'\;',r'\ ',r'\ \ ',r'\quad '])
        s=re.sub(r' (=|\+|-|<|>|\\cdot|\\equiv) ',lambda m:(g()if rng.random()<.6 else '')+' '+m[1]+' '+(g()if rng.random()<.6 else ''),s)
        s=re.sub(r'\\Sigma ',lambda m:m[0]+rng.choice(['',r'\,',r'\;']),s)
    if rng.random()<.5: s=re.sub(r'(?<!sum)(?<!sg)(?<!int)(_\{[^{}]*\})(\^\{[^{}]*\})',lambda m:m[1]+'{}'+m[2] if rng.random()<.8 else m[0],s)
    if rng.random()<.4: s=re.sub(r' \+\}',lambda m:c3(rng)+'}',s)
    if rng.random()<.7: s=stretch(s)
    if rng.random()<.5: s=s.replace(r'}{\sqrt{',r'}{\TS{')
    if rng.random()<.35: s=re.sub(r'(\\frac\{[^{}]*\}\{[^{}]*\}|\})\.$',lambda m:m[1]+r'\,\cdot',s)
    if rng.random()<.75: s=re.sub(r'\\(ge|le)(?![a-zA-Z])',r'\\\1qslant',s)
    if rng.random()<.5: s=s.replace(r'\epsilon',r'\varepsilon')
    return s
def compile(items,rng,tmp):
    t,first=doc(items,rng); open(tmp+'/a.tex','w').write(t)
    r=subprocess.run([TEX,'-X','compile','--keep-logs','-Z','continue-on-errors',tmp+'/a.tex'],capture_output=True,text=True,timeout=300)
    if not os.path.exists(tmp+'/a.pdf'): return None,r.stderr[-1500:]
    log=open(tmp+'/a.log',errors='ignore').read(); bad={int(x)-first for x in re.findall(r'^l\.(\d+)',log,re.M)}|{int(x)-first for x in re.findall(r'a\.tex:(\d+):',r.stderr)}
    return bad,log
def degrade(g,rng):
    """g: greyscale at 4x-ish of the app's 288 dpi crop (ink dark). Returns the crop the app would cut."""
    a=np.asarray(g,np.float32)
    s=rng.random()
    im=Image.fromarray(a.astype(np.uint8))
    if rng.random()<.35: im=im.rotate(rng.uniform(-.7,.7),Image.BICUBIC,expand=False,fillcolor=255)
    im=im.filter(ImageFilter.GaussianBlur(rng.uniform(.2,.95)))
    n=np.asarray(im,np.float32); sh=n.shape
    k=np.random.default_rng(rng.getrandbits(32)); lo=k.normal(0,rng.uniform(0,26),(sh[0]//6+2,sh[1]//6+2)); lo=np.asarray(Image.fromarray(lo.astype(np.float32)).resize((sh[1],sh[0]),Image.BILINEAR))
    if rng.random()<(.55 if HEAVY else .1): n=np.asarray(Image.blend(im,im.filter(ImageFilter.MinFilter(3)),rng.uniform(.3,1)),np.float32)
    worn=rng.random()<.35; th=rng.uniform(92,118) if worn else rng.uniform(112,190); b=(n+lo+k.normal(0,rng.uniform(0,18),sh))<th
    if worn or rng.random()<.1:
        # print that did not take: gaps in thin rules and strokes
        for _ in range(rng.randint(1,5)):
            y,x=int(k.integers(0,sh[0])),int(k.integers(0,sh[1])); q=int(k.integers(2,14)); t=int(k.integers(1,3)); b[y:y+t,x:x+q]=False
    if rng.random()<.12:
        for _ in range(rng.randint(1,6)):
            y,x=k.integers(0,sh[0]),k.integers(0,sh[1]); r=k.integers(1,3); b[max(0,y-r):y+r,max(0,x-r):x+r]=rng.random()<.7
    if HEAVY and rng.random()<.6:
        g=Image.fromarray(np.where(b,0,255).astype(np.uint8)); f=rng.uniform(.34,.5); g=g.resize((max(2,int(g.width*f)),max(2,int(g.height*f))),Image.BOX).resize(g.size,Image.BICUBIC)
        return g.point(lambda v:0 if v<rng_lo else v) if (rng_lo:=rng.randint(0,60)) else g
    return Image.fromarray(np.where(b,0,255).astype(np.uint8))
def finish(im400,rng):
    # bilevel 400 dpi scan -> rendered at 288 dpi -> trimmed with an 8 px margin
    w,h=im400.size; q=.72*rng.uniform(.93,1.07); g=im400.resize((max(1,round(w*q)),max(1,round(h*q))),rng.choice([Image.BOX,Image.BILINEAR,Image.BICUBIC,Image.HAMMING]))
    a=np.asarray(g); ys,xs=np.where(a<160)
    if len(ys)<12: return None
    g=g.crop((xs.min(),ys.min(),xs.max()+1,ys.max()+1)); m=8; o=Image.new('L',(g.width+2*m,g.height+2*m),255); o.paste(g,(m,m)); return o
def batch(items,labels,rng,scale=None):
    tmp=tempfile.mkdtemp(dir='/tmp'); out=[]
    try:
        bad,log=compile(items,rng,tmp)
        if bad is None: return out,log
        # the book's text is about 7.2 pt high on the PDF page against 10 pt here
        dpi=400*rng.uniform(.66,.80); subprocess.run(['pdftoppm','-r',f'{dpi:.1f}','-gray',tmp+'/a.pdf',tmp+'/p'],check=True,timeout=300)
        import glob
        pg=sorted(glob.glob(tmp+'/p*.pgm'),key=lambda x:int(re.search(r'-(\d+)\.pgm',x)[1]))
        if len(pg)!=len(items): return out,f'pages {len(pg)} items {len(items)}'
        for i,p in enumerate(pg):
            if i in bad: continue
            g=Image.open(p)
            if g.width>4200 or g.height>1500 or g.width<12: continue
            c=finish(degrade(g,rng),rng)
            if c is not None: out.append((c,labels[i]))
        return out,len(bad)
    finally: shutil.rmtree(tmp,ignore_errors=True)
