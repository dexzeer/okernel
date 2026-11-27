function handler(a,b){return (a*3+(b|0))|0}
function bigframe(x){var q=x,w=x+1,e=x+2,r=x+3,o1={a:q},o2={a:w};o1.b=o2.a+e;o2.b=o1.b+r;return (o1.b+o2.b)|0}
function d1(a,b){return (a+b+bigframe(b))|0}
function d2(a,b){return (a*3+b)|0}
var acc=7;for(var i=0;i<2000000;i++){acc=(acc+d1(acc,d2(acc,handler(acc,i))))|0;}
console.log('b5',acc);
