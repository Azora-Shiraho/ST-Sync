import fs from 'node:fs';
import {prepareFixture} from './verify-fixture.mjs';
const temp=prepareFixture();
try{console.log('Verified source fixture and temporary type-erased CSRF output');}
finally{fs.rmSync(temp,{recursive:true,force:true});}
