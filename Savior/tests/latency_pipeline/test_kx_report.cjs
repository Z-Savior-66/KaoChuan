const fs=require('node:fs');
const path=require('node:path');
const vm=require('node:vm');
const assert=require('node:assert/strict');
const root=path.resolve(process.argv[2]);
const sessions=[];
for(const run of fs.readdirSync(root,{withFileTypes:true}).filter(e=>e.isDirectory())){
  const parent=path.join(root,run.name);
  for(const entry of fs.readdirSync(parent,{withFileTypes:true}).filter(e=>e.isDirectory())){
    const file=path.join(parent,entry.name,'session.txt');
    if(fs.existsSync(file)&&/^received=90$/m.test(fs.readFileSync(file,'utf8')))
      sessions.push({dir:path.dirname(file),mtime:fs.statSync(file).mtimeMs});
  }
}
assert(sessions.length,'synthetic first-visible/skip-inference fixture missing');
const session=sessions.sort((a,b)=>b.mtime-a.mtime)[0].dir;
const html=fs.readFileSync(path.join(session,'index.html'),'utf8');
const code=html.match(/<script>([\s\S]*)<\/script>/)[1];
const elements=new Map();
const document={
  getElementById(id){if(!elements.has(id))elements.set(id,{value:0,max:0,textContent:'',children:[],appendChild(child){this.children.push(child)}});return elements.get(id)},
  createElement(){return {value:0,textContent:''}},
};
const context=vm.createContext({document,console});
vm.runInContext(code,context);
assert.equal(elements.get('round').children.length,1);
assert.match(elements.get('result').textContent,/请逐帧找到目标首次可见/);
// Source ordinal 41 is visible but was skipped by the detector in the fixture.
vm.runInContext("$('slider').value=rows().findIndex(f=>f.n===41);$('mark').onclick();",context);
assert.match(elements.get('events').textContent,/此帧检测 未记录/);
assert.match(elements.get('result').textContent,/首次非空检测：源帧相差 2 帧/);
assert.match(elements.get('result').textContent,/首次选中目标：源帧相差 3 帧/);
assert.match(elements.get('result').textContent,/首次成功发送：源帧相差 3 帧/);
const before=elements.get('slider').value;
elements.get('next').onclick();assert.equal(elements.get('slider').value,before+1);
elements.get('prev').onclick();assert.equal(elements.get('slider').value,before);
assert(fs.existsSync(path.join(session,elements.get('image').src)));
console.log('Kx HTML: navigation, local BMP links, skipped inference, manual first-visible marking and exact 2/3-frame gaps passed');
