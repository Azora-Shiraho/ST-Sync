import test from 'node:test';
import assert from 'node:assert/strict';
import {createScopedContinuityController} from '../src/scoped-continuity-controller.mjs';
// Unit boundaries: no DOM, real browser, HTTP, native source or writer-exclusion claim.
function fixture() {
    const receipt = Object.freeze({}); let valid = true, aborted = 0;
    const controller = createScopedContinuityController({browser:{
        freeze(){}, async drain(){return receipt;}, accepts(x){return valid && x === receipt;}, abort(){valid=false;aborted++;},
    }, server:{async stopAndDrain(){return {kind:'scoped-server-drain-result',productionEligible:false,
        fullApplicationConsistency:false,scopes:Array.from({length:9},(_,i)=>({scope:`unit-${i}`}))};}}});
    return {controller,revoke(){valid=false;},get aborted(){return aborted;}};
}
test('only completed controller result obtains one identity-bound hold',async()=>{
    const f=fixture(),c=f.controller;
    assert.throws(()=>c.acquireHold({}));
    const result=await c.run();
    assert.throws(()=>c.acquireHold({...result}));
    const hold=c.acquireHold(result);
    try {
        assert.equal(c.acceptsHold(hold),true);
        assert.equal(c.acceptsHold({...hold}),false);
        assert.equal(c.acceptsHold(JSON.parse(JSON.stringify(hold))),false);
        assert.equal(hold.productionEligible,false);assert.equal(hold.exportReady,false);
        assert.throws(()=>c.acquireHold(result));
    }finally{hold.release();}
    assert.equal(c.acceptsHold(hold),false);assert.equal(c.accepts(result),false);
    hold.release();assert.equal(f.aborted,1);
});
test('real controller revalidates underlying participant after completion',async()=>{
    const f=fixture(),c=f.controller,hold=c.acquireHold(await c.run());
    f.revoke();assert.equal(c.acceptsHold(hold),false);assert.equal(c.state,'failed');
});
test('cancellation survives completion and revokes custody',async()=>{
    const f=fixture(),c=f.controller,signal=new AbortController();
    const hold=c.acquireHold(await c.run(),{signal:signal.signal});signal.abort();
    assert.throws(()=>hold.assertCurrent());assert.equal(c.acceptsHold(hold),false);
});
test('already aborted hold cannot escape',async()=>{
    const f=fixture(),c=f.controller,signal=new AbortController();signal.abort();
    const result=await c.run();assert.throws(()=>c.acquireHold(result,{signal:signal.signal}));
    assert.equal(c.state,'failed');
});
test('deadline rechecked synchronously even with delayed timer dispatch',async()=>{
    const f=fixture(),c=f.controller,hold=c.acquireHold(await c.run(),{timeoutMs:2});
    const until=performance.now()+8;while(performance.now()<until){}
    assert.equal(c.acceptsHold(hold),false);assert.equal(c.state,'failed');
});
test('foreign controller cannot accept hold and invalid budget does not consume slot',async()=>{
    const a=fixture().controller,b=fixture().controller,result=await a.run();
    assert.throws(()=>a.acquireHold(result,{timeoutMs:Infinity}));
    const hold=a.acquireHold(result);try{assert.equal(b.acceptsHold(hold),false);}finally{hold.release();}
});
