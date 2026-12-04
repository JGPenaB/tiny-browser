// Errors made in a script from a file, for tests/pages/errorstack.html: the line and column of each frame is part of
// what the page expects, so nothing here can move
function named() { return new Error('x').stack; }
var anon = function () { return new Error('y').stack; };
var o = { m: function () { return new Error('z').stack; }, n() { return named(); } };
function deep() { return o.m(); }
function readUndefined() { try { undefined.foo; } catch (e) { return e.stack; } }
function callMissing() { try { var q = {}; q.nope(); } catch (e) { return e.stack; } }
function callNull() { try { null(); } catch (e) { return e.stack; } }
class K { constructor() { this.s = new Error('k').stack; } meth() { return new Error('m').stack; } static st() { return new Error('s').stack; } }
function arrow() { var f = () => new Error('a').stack; return f(); }
function viaCall() { return named.call(null); }
function thrown() { try { throw new TypeError('t'); } catch (e) { return e.stack; } }
function ctorCall() { return new K().s; }
function getter() { var g = { get p() { return new Error('g').stack; } }; return g.p; }
function callback() { return [1].map(function cb() { return new Error('cb').stack; })[0]; }
var fromFile = {
  named: named(), anon: anon(), method: o.m(), shorthand: o.n(), deep: deep(), readUndefined: readUndefined(),
  callMissing: callMissing(), callNull: callNull(), construct: ctorCall(), classMethod: new K().meth(), staticMethod: K.st(),
  arrow: arrow(), viaCall: viaCall(), thrown: thrown(), getter: getter(), callback: callback()
};
