src = open('tests/web/test_css.c', encoding='utf-8').read().split('\n')
probe = r'''    {   // PROBE
        static const char* cases[6] = {
            "#q{margin:7px}",
            "#q{margin:var(--zz, 7px)}",
            ":root{--zz:7px} #q{margin:var(--zz)}",
            "#q{padding:var(--zz, 7px)}",
            "#q{margin:1px 2px 3px 4px}",
            "#q{margin:var(--zz, 1px 2px 3px 4px)}",
        };
        for (int i = 0; i < 6; i++) {
            load("<p id=q>x</p>", cases[i]);
            s = S("q");
            printf("PB%d m=%d,%d,%d,%d p=%d,%d,%d,%d\\n", i,
                   s?PXV(s->margin[0].px):-1, s?PXV(s->margin[1].px):-1,
                   s?PXV(s->margin[2].px):-1, s?PXV(s->margin[3].px):-1,
                   s?PXV(s->padding[0].px):-1, s?PXV(s->padding[1].px):-1,
                   s?PXV(s->padding[2].px):-1, s?PXV(s->padding[3].px):-1);
        }
    }'''.split('\n')
out = src[:88] + probe + src[88:]
open('/tmp/probe_css.c','w',encoding='utf-8').write('\n'.join(out))
print('ok')
