#include "rich_parse.h"

// Character references: numeric ones (with the Windows-1252 remap browsers apply), the HTML4 set and a large part of
// the HTML5 set. The table is one compact string ("name=HEX", a leading '!' marks the names that HTML also accepts
// without the closing semicolon) that is parsed once, on first use.
namespace eve::rich::detail {
namespace {
struct Entity {
    std::string_view name;
    char32_t cp;
    bool legacy;
};

constexpr std::string_view kEntities =
    // Latin-1 and the basic markup characters: legacy, so "&copy" and "&amp" work without a semicolon.
    "!nbsp=A0 !iexcl=A1 !cent=A2 !pound=A3 !curren=A4 !yen=A5 !brvbar=A6 !sect=A7 !uml=A8 !copy=A9 !ordf=AA !laquo=AB "
    "!not=AC !shy=AD !reg=AE !macr=AF !deg=B0 !plusmn=B1 !sup2=B2 !sup3=B3 !acute=B4 !micro=B5 !para=B6 !middot=B7 "
    "!cedil=B8 !sup1=B9 !ordm=BA !raquo=BB !frac14=BC !frac12=BD !frac34=BE !iquest=BF !Agrave=C0 !Aacute=C1 "
    "!Acirc=C2 !Atilde=C3 !Auml=C4 !Aring=C5 !AElig=C6 !Ccedil=C7 !Egrave=C8 !Eacute=C9 !Ecirc=CA !Euml=CB "
    "!Igrave=CC !Iacute=CD !Icirc=CE !Iuml=CF !ETH=D0 !Ntilde=D1 !Ograve=D2 !Oacute=D3 !Ocirc=D4 !Otilde=D5 "
    "!Ouml=D6 !times=D7 !Oslash=D8 !Ugrave=D9 !Uacute=DA !Ucirc=DB !Uuml=DC !Yacute=DD !THORN=DE !szlig=DF "
    "!agrave=E0 !aacute=E1 !acirc=E2 !atilde=E3 !auml=E4 !aring=E5 !aelig=E6 !ccedil=E7 !egrave=E8 !eacute=E9 "
    "!ecirc=EA !euml=EB !igrave=EC !iacute=ED !icirc=EE !iuml=EF !eth=F0 !ntilde=F1 !ograve=F2 !oacute=F3 "
    "!ocirc=F4 !otilde=F5 !ouml=F6 !divide=F7 !oslash=F8 !ugrave=F9 !uacute=FA !ucirc=FB !uuml=FC !yacute=FD "
    "!thorn=FE !yuml=FF !amp=26 !lt=3C !gt=3E !quot=22 !AMP=26 !LT=3C !GT=3E !QUOT=22 !COPY=A9 !REG=AE "
    // The rest of HTML4.
    "OElig=152 oelig=153 Scaron=160 scaron=161 Yuml=178 fnof=192 circ=2C6 tilde=2DC "
    "Alpha=391 Beta=392 Gamma=393 Delta=394 Epsilon=395 Zeta=396 Eta=397 Theta=398 Iota=399 Kappa=39A Lambda=39B "
    "Mu=39C Nu=39D Xi=39E Omicron=39F Pi=3A0 Rho=3A1 Sigma=3A3 Tau=3A4 Upsilon=3A5 Phi=3A6 Chi=3A7 Psi=3A8 Omega=3A9 "
    "alpha=3B1 beta=3B2 gamma=3B3 delta=3B4 epsilon=3B5 zeta=3B6 eta=3B7 theta=3B8 iota=3B9 kappa=3BA lambda=3BB "
    "mu=3BC nu=3BD xi=3BE omicron=3BF pi=3C0 rho=3C1 sigmaf=3C2 sigma=3C3 tau=3C4 upsilon=3C5 phi=3C6 chi=3C7 "
    "psi=3C8 omega=3C9 thetasym=3D1 upsih=3D2 piv=3D6 "
    "ensp=2002 emsp=2003 thinsp=2009 zwnj=200C zwj=200D lrm=200E rlm=200F ndash=2013 mdash=2014 lsquo=2018 "
    "rsquo=2019 sbquo=201A ldquo=201C rdquo=201D bdquo=201E dagger=2020 Dagger=2021 bull=2022 hellip=2026 "
    "permil=2030 prime=2032 Prime=2033 lsaquo=2039 rsaquo=203A oline=203E frasl=2044 euro=20AC image=2111 "
    "weierp=2118 real=211C trade=2122 alefsym=2135 larr=2190 uarr=2191 rarr=2192 darr=2193 harr=2194 crarr=21B5 "
    "lArr=21D0 uArr=21D1 rArr=21D2 dArr=21D3 hArr=21D4 forall=2200 part=2202 exist=2203 empty=2205 nabla=2207 "
    "isin=2208 notin=2209 ni=220B prod=220F sum=2211 minus=2212 lowast=2217 radic=221A prop=221D infin=221E "
    "ang=2220 and=2227 or=2228 cap=2229 cup=222A int=222B there4=2234 sim=223C cong=2245 asymp=2248 ne=2260 "
    "equiv=2261 le=2264 ge=2265 sub=2282 sup=2283 nsub=2284 sube=2286 supe=2287 oplus=2295 otimes=2297 perp=22A5 "
    "sdot=22C5 lceil=2308 rceil=2309 lfloor=230A rfloor=230B lang=27E8 rang=27E9 loz=25CA spades=2660 clubs=2663 "
    "hearts=2665 diams=2666 "
    // ASCII names and whitespace.
    "Tab=9 NewLine=A excl=21 num=23 dollar=24 percnt=25 apos=27 lpar=28 rpar=29 ast=2A midast=2A plus=2B comma=2C "
    "period=2E sol=2F colon=3A semi=3B equals=3D quest=3F commat=40 lsqb=5B lbrack=5B bsol=5C rsqb=5D rbrack=5D "
    "Hat=5E lowbar=5F UnderBar=5F grave=60 DiacriticalGrave=60 lcub=7B lbrace=7B verbar=7C vert=7C VerticalLine=7C "
    "rcub=7D rbrace=7D NonBreakingSpace=A0 die=A8 Dot=A8 DoubleDot=A8 circledR=AE strns=AF pm=B1 PlusMinus=B1 "
    "DiacriticalAcute=B4 centerdot=B7 CenterDot=B7 Cedilla=B8 half=BD div=F7 angst=C5 "
    // Latin Extended-A.
    "Amacr=100 amacr=101 Abreve=102 abreve=103 Aogon=104 aogon=105 Cacute=106 cacute=107 Ccirc=108 ccirc=109 "
    "Cdot=10A cdot=10B Ccaron=10C ccaron=10D Dcaron=10E dcaron=10F Dstrok=110 dstrok=111 Emacr=112 emacr=113 "
    "Edot=116 edot=117 Eogon=118 eogon=119 Ecaron=11A ecaron=11B Gcirc=11C gcirc=11D Gbreve=11E gbreve=11F "
    "Gdot=120 gdot=121 Gcedil=122 Hcirc=124 hcirc=125 Hstrok=126 hstrok=127 Itilde=128 itilde=129 Imacr=12A "
    "imacr=12B Iogon=12E iogon=12F Idot=130 imath=131 inodot=131 IJlig=132 ijlig=133 Jcirc=134 jcirc=135 "
    "Kcedil=136 kcedil=137 kgreen=138 Lacute=139 lacute=13A Lcedil=13B lcedil=13C Lcaron=13D lcaron=13E "
    "Lmidot=13F lmidot=140 Lstrok=141 lstrok=142 Nacute=143 nacute=144 Ncedil=145 ncedil=146 Ncaron=147 "
    "ncaron=148 napos=149 ENG=14A eng=14B Omacr=14C omacr=14D Odblac=150 odblac=151 Racute=154 racute=155 "
    "Rcedil=156 rcedil=157 Rcaron=158 rcaron=159 Sacute=15A sacute=15B Scirc=15C scirc=15D Scedil=15E scedil=15F "
    "Tcedil=162 tcedil=163 Tcaron=164 tcaron=165 Tstrok=166 tstrok=167 Utilde=168 utilde=169 Umacr=16A umacr=16B "
    "Ubreve=16C ubreve=16D Uring=16E uring=16F Udblac=170 udblac=171 Uogon=172 uogon=173 Wcirc=174 wcirc=175 "
    "Ycirc=176 ycirc=177 Zacute=179 zacute=17A Zdot=17B zdot=17C Zcaron=17D zcaron=17E gacute=1F5 jmath=237 "
    // Modifiers and Greek variants.
    "caron=2C7 Hacek=2C7 breve=2D8 Breve=2D8 dot=2D9 DiacriticalDot=2D9 ring=2DA ogon=2DB DiacriticalTilde=2DC "
    "dblac=2DD DiacriticalDoubleAcute=2DD epsi=3B5 epsiv=3F5 varepsilon=3F5 straightepsilon=3F5 thetav=3D1 "
    "vartheta=3D1 Upsi=3D2 phiv=3D5 varphi=3D5 straightphi=3D5 varpi=3D6 rhov=3F1 varrho=3F1 sigmav=3C2 "
    "varsigma=3C2 kappav=3F0 varkappa=3F0 Gammad=3DC gammad=3DD digamma=3DD ohm=3A9 "
    // General punctuation and spaces.
    "emsp13=2004 emsp14=2005 numsp=2007 puncsp=2008 ThinSpace=2009 hairsp=200A VeryThinSpace=200A "
    "ZeroWidthSpace=200B NegativeVeryThinSpace=200B NegativeThinSpace=200B NegativeMediumSpace=200B "
    "NegativeThickSpace=200B hyphen=2010 dash=2010 horbar=2015 Verbar=2016 Vert=2016 OpenCurlyQuote=2018 "
    "rsquor=2019 CloseCurlyQuote=2019 lsquor=201A OpenCurlyDoubleQuote=201C rdquor=201D CloseCurlyDoubleQuote=201D "
    "ldquor=201E ddagger=2021 bullet=2022 nldr=2025 mldr=2026 pertenk=2031 tprime=2034 bprime=2035 backprime=2035 "
    "OverBar=203E caret=2041 hybull=2043 bsemi=204F qprime=2057 MediumSpace=205F NoBreak=2060 ApplyFunction=2061 "
    "af=2061 InvisibleTimes=2062 it=2062 InvisibleComma=2063 ic=2063 tdot=20DB TripleDot=20DB DotDot=20DC "
    // Letterlike symbols and number forms.
    "Copf=2102 complexes=2102 incare=2105 hamilt=210B HilbertSpace=210B Hscr=210B Hfr=210C Poincareplane=210C "
    "quaternions=210D Hopf=210D planckh=210E planck=210F hbar=210F plankv=210F hslash=210F Iscr=2110 "
    "imagline=2110 Im=2111 imagpart=2111 Ifr=2111 Lscr=2112 lagran=2112 Laplacetrf=2112 ell=2113 Nopf=2115 "
    "naturals=2115 numero=2116 copysr=2117 wp=2118 Popf=2119 primes=2119 rationals=211A Qopf=211A Rscr=211B "
    "realine=211B Re=211C realpart=211C Rfr=211C reals=211D Ropf=211D rx=211E TRADE=2122 integers=2124 Zopf=2124 "
    "mho=2127 aleph=2135 beth=2136 gimel=2137 daleth=2138 frac13=2153 frac23=2154 frac15=2155 frac25=2156 "
    "frac35=2157 frac45=2158 frac16=2159 frac56=215A frac18=215B frac38=215C frac58=215D frac78=215E "
    // Arrows.
    "leftarrow=2190 LeftArrow=2190 slarr=2190 ShortLeftArrow=2190 uparrow=2191 UpArrow=2191 ShortUpArrow=2191 "
    "rightarrow=2192 RightArrow=2192 srarr=2192 ShortRightArrow=2192 downarrow=2193 DownArrow=2193 "
    "ShortDownArrow=2193 leftrightarrow=2194 LeftRightArrow=2194 varr=2195 updownarrow=2195 UpDownArrow=2195 "
    "nwarr=2196 UpperLeftArrow=2196 nwarrow=2196 nearr=2197 UpperRightArrow=2197 nearrow=2197 searr=2198 "
    "searrow=2198 LowerRightArrow=2198 swarr=2199 swarrow=2199 LowerLeftArrow=2199 nlarr=219A nleftarrow=219A "
    "nrarr=219B nrightarrow=219B rarrw=219D rightsquigarrow=219D Larr=219E twoheadleftarrow=219E Uarr=219F "
    "Rarr=21A0 twoheadrightarrow=21A0 Darr=21A1 larrtl=21A2 leftarrowtail=21A2 rarrtl=21A3 rightarrowtail=21A3 "
    "map=21A6 mapsto=21A6 RightTeeArrow=21A6 larrhk=21A9 hookleftarrow=21A9 rarrhk=21AA hookrightarrow=21AA "
    "harrw=21AD leftrightsquigarrow=21AD nharr=21AE nleftrightarrow=21AE lsh=21B0 Lsh=21B0 rsh=21B1 Rsh=21B1 "
    "cularr=21B6 curvearrowleft=21B6 curarr=21B7 curvearrowright=21B7 olarr=21BA circlearrowleft=21BA "
    "orarr=21BB circlearrowright=21BB lharu=21BC leftharpoonup=21BC lhard=21BD leftharpoondown=21BD "
    "rharu=21C0 rightharpoonup=21C0 rhard=21C1 rightharpoondown=21C1 rlarr=21C4 rightleftarrows=21C4 "
    "lrarr=21C6 leftrightarrows=21C6 llarr=21C7 leftleftarrows=21C7 uuarr=21C8 upuparrows=21C8 rrarr=21C9 "
    "rightrightarrows=21C9 ddarr=21CA downdownarrows=21CA lrhar=21CB leftrightharpoons=21CB rlhar=21CC "
    "rightleftharpoons=21CC nlArr=21CD nLeftarrow=21CD nhArr=21CE nLeftrightarrow=21CE nrArr=21CF "
    "nRightarrow=21CF Leftarrow=21D0 DoubleLeftArrow=21D0 Uparrow=21D1 DoubleUpArrow=21D1 Rightarrow=21D2 "
    "Implies=21D2 DoubleRightArrow=21D2 Downarrow=21D3 DoubleDownArrow=21D3 Leftrightarrow=21D4 "
    "DoubleLeftRightArrow=21D4 iff=21D4 vArr=21D5 Updownarrow=21D5 DoubleUpDownArrow=21D5 nwArr=21D6 neArr=21D7 "
    "seArr=21D8 swArr=21D9 lAarr=21DA Lleftarrow=21DA rAarr=21DB Rrightarrow=21DB zigrarr=21DD larrb=21E4 "
    "LeftArrowBar=21E4 rarrb=21E5 RightArrowBar=21E5 duarr=21F5 DownArrowUpArrow=21F5 "
    "xlarr=27F5 longleftarrow=27F5 LongLeftArrow=27F5 xrarr=27F6 longrightarrow=27F6 LongRightArrow=27F6 "
    "xharr=27F7 longleftrightarrow=27F7 LongLeftRightArrow=27F7 xlArr=27F8 Longleftarrow=27F8 "
    "DoubleLongLeftArrow=27F8 xrArr=27F9 Longrightarrow=27F9 DoubleLongRightArrow=27F9 xhArr=27FA "
    "Longleftrightarrow=27FA DoubleLongLeftRightArrow=27FA xmap=27FC longmapsto=27FC dzigrarr=27FF "
    // Mathematical operators.
    "ForAll=2200 comp=2201 complement=2201 PartialD=2202 Exists=2203 nexist=2204 NotExists=2204 nexists=2204 "
    "emptyset=2205 emptyv=2205 varnothing=2205 Del=2207 isinv=2208 Element=2208 in=2208 NotElement=2209 "
    "notinva=2209 niv=220B ReverseElement=220B SuchThat=220B notni=220C notniva=220C NotReverseElement=220C "
    "Product=220F coprod=2210 Coproduct=2210 Sum=2211 mnplus=2213 mp=2213 MinusPlus=2213 plusdo=2214 "
    "dotplus=2214 setmn=2216 setminus=2216 Backslash=2216 ssetmn=2216 smallsetminus=2216 compfn=2218 "
    "SmallCircle=2218 Sqrt=221A propto=221D Proportional=221D vprop=221D varpropto=221D angrt=221F angle=2220 "
    "angmsd=2221 measuredangle=2221 angsph=2222 mid=2223 VerticalBar=2223 smid=2223 shortmid=2223 nmid=2224 "
    "NotVerticalBar=2224 nsmid=2224 nshortmid=2224 par=2225 parallel=2225 DoubleVerticalBar=2225 spar=2225 "
    "shortparallel=2225 npar=2226 nparallel=2226 NotDoubleVerticalBar=2226 nspar=2226 nshortparallel=2226 "
    "wedge=2227 vee=2228 Integral=222B Int=222C tint=222D iiint=222D conint=222E oint=222E ContourIntegral=222E "
    "Conint=222F DoubleContourIntegral=222F Cconint=2230 cwint=2231 cwconint=2232 ClockwiseContourIntegral=2232 "
    "awconint=2233 CounterClockwiseContourIntegral=2233 therefore=2234 Therefore=2234 becaus=2235 because=2235 "
    "Because=2235 ratio=2236 Colon=2237 Proportion=2237 minusd=2238 dotminus=2238 Tilde=223C thksim=223C "
    "thicksim=223C bsim=223D backsim=223D wreath=2240 VerticalTilde=2240 wr=2240 nsim=2241 NotTilde=2241 "
    "esim=2242 EqualTilde=2242 eqsim=2242 sime=2243 TildeEqual=2243 simeq=2243 nsime=2244 nsimeq=2244 "
    "NotTildeEqual=2244 TildeFullEqual=2245 simne=2246 ncong=2247 NotTildeFullEqual=2247 ap=2248 TildeTilde=2248 "
    "approx=2248 thkap=2248 thickapprox=2248 nap=2249 NotTildeTilde=2249 napprox=2249 ape=224A approxeq=224A "
    "bcong=224C backcong=224C asympeq=224D CupCap=224D bump=224E HumpDownHump=224E Bumpeq=224E bumpe=224F "
    "HumpEqual=224F bumpeq=224F esdot=2250 DotEqual=2250 doteq=2250 eDot=2251 doteqdot=2251 efDot=2252 "
    "fallingdotseq=2252 erDot=2253 risingdotseq=2253 colone=2254 coloneq=2254 Assign=2254 ecolon=2255 "
    "eqcolon=2255 ecir=2256 eqcirc=2256 cire=2257 circeq=2257 wedgeq=2259 veeeq=225A trie=225C triangleq=225C "
    "equest=225F questeq=225F NotEqual=2260 Congruent=2261 nequiv=2262 NotCongruent=2262 leq=2264 "
    "GreaterEqual=2265 geq=2265 lE=2266 LessFullEqual=2266 leqq=2266 gE=2267 GreaterFullEqual=2267 geqq=2267 "
    "lnE=2268 lneqq=2268 gnE=2269 gneqq=2269 Lt=226A NestedLessLess=226A ll=226A Gt=226B NestedGreaterGreater=226B "
    "gg=226B twixt=226C between=226C NotCupCap=226D nlt=226E NotLess=226E nless=226E ngt=226F NotGreater=226F "
    "ngtr=226F nle=2270 NotLessEqual=2270 nleq=2270 nge=2271 NotGreaterEqual=2271 ngeq=2271 lsim=2272 "
    "LessTilde=2272 lesssim=2272 gsim=2273 gtrsim=2273 GreaterTilde=2273 nlsim=2274 NotLessTilde=2274 "
    "ngsim=2275 NotGreaterTilde=2275 lg=2276 lessgtr=2276 LessGreater=2276 gl=2277 gtrless=2277 GreaterLess=2277 "
    "ntlg=2278 NotLessGreater=2278 ntgl=2279 NotGreaterLess=2279 pr=227A Precedes=227A prec=227A sc=227B "
    "Succeeds=227B succ=227B prcue=227C PrecedesSlantEqual=227C preccurlyeq=227C sccue=227D "
    "SucceedsSlantEqual=227D succcurlyeq=227D prsim=227E precsim=227E PrecedesTilde=227E scsim=227F "
    "succsim=227F SucceedsTilde=227F npr=2280 nprec=2280 NotPrecedes=2280 nsc=2281 nsucc=2281 NotSucceeds=2281 "
    "subset=2282 supset=2283 Superset=2283 nsup=2285 SubsetEqual=2286 subseteq=2286 supseteq=2287 "
    "SupersetEqual=2287 nsube=2288 nsubseteq=2288 NotSubsetEqual=2288 nsupe=2289 nsupseteq=2289 "
    "NotSupersetEqual=2289 subne=228A subsetneq=228A supne=228B supsetneq=228B cupdot=228D uplus=228E "
    "UnionPlus=228E sqsub=228F SquareSubset=228F sqsubset=228F sqsup=2290 SquareSuperset=2290 sqsupset=2290 "
    "sqsube=2291 SquareSubsetEqual=2291 sqsubseteq=2291 sqsupe=2292 SquareSupersetEqual=2292 sqsupseteq=2292 "
    "sqcap=2293 SquareIntersection=2293 sqcup=2294 SquareUnion=2294 CirclePlus=2295 ominus=2296 CircleMinus=2296 "
    "CircleTimes=2297 osol=2298 odot=2299 CircleDot=2299 ocir=229A circledcirc=229A oast=229B circledast=229B "
    "odash=229D circleddash=229D plusb=229E boxplus=229E minusb=229F boxminus=229F timesb=22A0 boxtimes=22A0 "
    "sdotb=22A1 dotsquare=22A1 vdash=22A2 RightTee=22A2 dashv=22A3 LeftTee=22A3 top=22A4 DownTee=22A4 "
    "bottom=22A5 bot=22A5 UpTee=22A5 models=22A7 vDash=22A8 DoubleRightTee=22A8 Vdash=22A9 Vvdash=22AA "
    "VDash=22AB nvdash=22AC nvDash=22AD nVdash=22AE nVDash=22AF vltri=22B2 vartriangleleft=22B2 "
    "LeftTriangle=22B2 vrtri=22B3 vartriangleright=22B3 RightTriangle=22B3 ltrie=22B4 trianglelefteq=22B4 "
    "LeftTriangleEqual=22B4 rtrie=22B5 trianglerighteq=22B5 RightTriangleEqual=22B5 origof=22B6 imof=22B7 "
    "mumap=22B8 multimap=22B8 hercon=22B9 intcal=22BA intercal=22BA veebar=22BB barvee=22BD angrtvb=22BE "
    "lrtri=22BF xwedge=22C0 Wedge=22C0 bigwedge=22C0 xvee=22C1 Vee=22C1 bigvee=22C1 xcap=22C2 Intersection=22C2 "
    "bigcap=22C2 xcup=22C3 Union=22C3 bigcup=22C3 diam=22C4 diamond=22C4 Diamond=22C4 sstarf=22C6 Star=22C6 "
    "divonx=22C7 divideontimes=22C7 bowtie=22C8 ltimes=22C9 rtimes=22CA lthree=22CB leftthreetimes=22CB "
    "rthree=22CC rightthreetimes=22CC bsime=22CD backsimeq=22CD cuvee=22CE curlyvee=22CE cuwed=22CF "
    "curlywedge=22CF Sub=22D0 Subset=22D0 Sup=22D1 Supset=22D1 Cap=22D2 Cup=22D3 fork=22D4 pitchfork=22D4 "
    "epar=22D5 ltdot=22D6 lessdot=22D6 gtdot=22D7 gtrdot=22D7 Ll=22D8 Gg=22D9 ggg=22D9 leg=22DA "
    "LessEqualGreater=22DA lesseqgtr=22DA gel=22DB gtreqless=22DB GreaterEqualLess=22DB cuepr=22DE "
    "curlyeqprec=22DE cuesc=22DF curlyeqsucc=22DF lnsim=22E6 gnsim=22E7 prnsim=22E8 precnsim=22E8 scnsim=22E9 "
    "succnsim=22E9 vellip=22EE ctdot=22EF utdot=22F0 dtdot=22F1 "
    // Technical, box drawing, blocks, shapes and miscellaneous symbols.
    "LeftCeiling=2308 RightCeiling=2309 LeftFloor=230A RightFloor=230B telrec=2315 target=2316 ulcorn=231C "
    "urcorn=231D dlcorn=231E drcorn=231F frown=2322 sfrown=2322 smile=2323 ssmile=2323 cylcty=232D "
    "profalar=232E topbot=2336 ovbar=233D solbar=233F angzarr=237C lmoust=23B0 rmoust=23B1 tbrk=23B4 "
    "OverBracket=23B4 bbrk=23B5 UnderBracket=23B5 OverParenthesis=23DC UnderParenthesis=23DD OverBrace=23DE "
    "UnderBrace=23DF trpezium=23E2 elinters=23E7 blank=2423 oS=24C8 circledS=24C8 boxh=2500 HorizontalLine=2500 "
    "boxv=2502 boxdr=250C boxdl=2510 boxur=2514 boxul=2518 boxvr=251C boxvl=2524 boxhd=252C boxhu=2534 "
    "boxvh=253C boxH=2550 boxV=2551 boxdR=2552 boxDr=2553 boxDR=2554 boxdL=2555 boxDl=2556 boxDL=2557 "
    "boxuR=2558 boxUr=2559 boxUR=255A boxuL=255B boxUl=255C boxUL=255D boxvR=255E boxVr=255F boxVR=2560 "
    "boxvL=2561 boxVl=2562 boxVL=2563 boxHd=2564 boxhD=2565 boxHD=2566 boxHu=2567 boxhU=2568 boxHU=2569 "
    "boxvH=256A boxVh=256B boxVH=256C uhblk=2580 lhblk=2584 block=2588 blk14=2591 blk12=2592 blk34=2593 "
    "squ=25A1 square=25A1 Square=25A1 squf=25AA squarf=25AA blacksquare=25AA FilledVerySmallSquare=25AA "
    "EmptyVerySmallSquare=25AB rect=25AD marker=25AE fltns=25B1 xutri=25B3 bigtriangleup=25B3 utrif=25B4 "
    "blacktriangle=25B4 utri=25B5 triangle=25B5 rtrif=25B8 blacktriangleright=25B8 rtri=25B9 triangleright=25B9 "
    "xdtri=25BD bigtriangledown=25BD dtrif=25BE blacktriangledown=25BE dtri=25BF triangledown=25BF ltrif=25C2 "
    "blacktriangleleft=25C2 ltri=25C3 triangleleft=25C3 lozenge=25CA cir=25CB tridot=25EC xcirc=25EF "
    "bigcirc=25EF ultri=25F8 urtri=25F9 lltri=25FA EmptySmallSquare=25FB FilledSmallSquare=25FC starf=2605 "
    "bigstar=2605 star=2606 phone=260E female=2640 male=2642 spadesuit=2660 clubsuit=2663 heartsuit=2665 "
    "diamondsuit=2666 sung=266A flat=266D natur=266E natural=266E sharp=266F check=2713 checkmark=2713 "
    "cross=2717 malt=2720 maltese=2720 sext=2736 VerticalSeparator=2758 lbbrk=2772 rbbrk=2773 "
    "langle=27E8 LeftAngleBracket=27E8 rangle=27E9 RightAngleBracket=27E9 Lang=27EA Rang=27EB loang=27EC "
    "roang=27ED fflig=FB00 filig=FB01 fllig=FB02 ffilig=FB03 ffllig=FB04";

constexpr int hexValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

const std::vector<Entity>& entities() {
    static const std::vector<Entity> table = [] {
        std::vector<Entity> list;
        list.reserve(1400);
        std::string_view rest = kEntities;
        while (true) {
            const size_t begin = rest.find_first_not_of(' ');
            if (begin == std::string_view::npos) break;
            rest.remove_prefix(begin);
            const size_t end = rest.find(' ');
            std::string_view token = rest.substr(0, end);
            rest.remove_prefix(token.size());
            const bool legacy = token.starts_with('!');
            if (legacy) token.remove_prefix(1);
            const size_t eq = token.find('=');
            char32_t cp = 0;
            for (const char c : token.substr(eq + 1)) cp = cp * 16 + static_cast<char32_t>(hexValue(c));
            list.push_back({token.substr(0, eq), cp, legacy});
        }
        std::ranges::sort(list, {}, &Entity::name);
        return list;
    }();
    return table;
}

const Entity* findEntity(std::wstring_view name) {
    char narrow[48];
    if (name.empty() || name.size() >= sizeof narrow) return nullptr;
    for (size_t i = 0; i < name.size(); ++i) narrow[i] = static_cast<char>(name[i]);
    const std::string_view key(narrow, name.size());
    const auto& list = entities();
    const auto it = std::ranges::lower_bound(list, key, {}, &Entity::name);
    return it != list.end() && it->name == key ? &*it : nullptr;
}

constexpr int digitValue(wchar_t c, bool hex) noexcept {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (hex && c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (hex && c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}
}

void appendCodePoint(std::wstring& out, char32_t cp) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x10000) {
        out.push_back(static_cast<wchar_t>(cp));
    } else {
        cp -= 0x10000;
        out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
        out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
    }
}

size_t matchReference(std::wstring_view s, size_t pos, RefMode mode, std::wstring& out) {
    size_t i = pos + 1;
    if (i >= s.size()) return 0;
    if (s[i] == L'#') {
        ++i;
        const bool hex = i < s.size() && (s[i] == L'x' || s[i] == L'X');
        if (hex) ++i;
        const size_t first = i;
        char32_t value = 0;
        bool overflow = false;
        for (int d; i < s.size() && (d = digitValue(s[i], hex)) >= 0; ++i) {
            if (overflow) continue;
            value = value * (hex ? 16 : 10) + static_cast<char32_t>(d);
            overflow = value > 0x10FFFF;
        }
        const size_t digits = i - first;
        if (digits == 0) return 0;
        const bool semicolon = i < s.size() && s[i] == L';';
        if (mode == RefMode::strict && (!semicolon || digits > (hex ? 6u : 7u))) return 0;
        if (semicolon) ++i;
        if (overflow || value == 0) value = 0xFFFD;
        else if (value >= 0x80 && value <= 0x9F) value = kWindows1252[value - 0x80];
        appendCodePoint(out, value);
        return i - pos;
    }
    size_t end = i;
    while (end < s.size() && end - i < 40 && isAsciiAlnum(s[end])) ++end;
    const size_t length = end - i;
    if (length == 0 || length >= 40) return 0;
    if (end < s.size() && s[end] == L';') {
        if (const Entity* e = findEntity(s.substr(i, length))) {
            appendCodePoint(out, e->cp);
            return end + 1 - pos;
        }
    }
    if (mode == RefMode::strict) return 0;
    // Legacy names are accepted without a semicolon, even as the prefix of a longer run ("&copyright").
    for (size_t k = std::min<size_t>(length, 6); k >= 2; --k) {
        const Entity* e = findEntity(s.substr(i, k));
        if (!e || !e->legacy) continue;
        if (mode == RefMode::attribute && i + k < s.size() && (s[i + k] == L'=' || isAsciiAlnum(s[i + k]))) return 0;
        appendCodePoint(out, e->cp);
        return i + k - pos;
    }
    return 0;
}

std::wstring decodeReferences(std::wstring_view text, RefMode mode) {
    size_t amp = text.find(L'&');
    if (amp == npos) return std::wstring(text);
    std::wstring out;
    out.reserve(text.size());
    size_t i = 0;
    while (amp != npos) {
        out.append(text, i, amp - i);
        const size_t used = matchReference(text, amp, mode, out);
        if (used == 0) {
            out.push_back(L'&');
            i = amp + 1;
        } else {
            i = amp + used;
        }
        amp = text.find(L'&', i);
    }
    out.append(text, i, npos);
    return out;
}
}

namespace eve::rich {
std::wstring decodeEntities(std::wstring_view text) {
    try {
        return detail::decodeReferences(text, detail::RefMode::text);
    } catch (const std::exception&) {
        return std::wstring(text);
    }
}
}
