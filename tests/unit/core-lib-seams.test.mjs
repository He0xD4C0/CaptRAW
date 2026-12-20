import test from 'node:test';
import assert from 'node:assert/strict';
import {readdir,readFile} from 'node:fs/promises';
import {dirname,join,relative,resolve,sep} from 'node:path';

const root=process.cwd();
const trees={core:join(root,'core'),lib:join(root,'lib')};
const sourcePattern=/\.(?:h|hpp|c|cc|cpp)$/;
const includePattern=/^\s*#\s*include\s*[<"]([^>"]+)[>"]/;
const coreOwned=/^captraw\/(?:protocol|rpc)\//;
const libOwned=/^captraw\//;

async function walk(directory){
  const result=[];
  for(const entry of await readdir(directory,{withFileTypes:true})){
    if(entry.name==='third_party')continue;
    const path=join(directory,entry.name);
    if(entry.isDirectory())result.push(...await walk(path));
    else if(entry.isFile())result.push(path);
  }
  return result;
}

async function includes(tree){
  const base=trees[tree];
  const entries=[];
  for(const file of await walk(base)){
    if(!sourcePattern.test(file))continue;
    const text=await readFile(file,'utf8');
    for(const [index,line] of text.split(/\r?\n/).entries()){
      const match=includePattern.exec(line);
      if(match)entries.push({file,line:index+1,include:match[1]});
    }
  }
  return entries;
}

function crossTreeViolation(tree,entry){
  const {file,include}=entry;
  if(/(?:^|\/)(?:native|apps|packages)\//.test(include))return 'outside-tree include';
  if(tree==='core'&&/(?:^|\/)lib\//.test(include))return 'core includes lib';
  if(tree==='lib'&&/(?:^|\/)core\//.test(include))return 'lib includes core';
  if(include.startsWith('captraw/')){
    if(tree==='core'&&!coreOwned.test(include))return 'core includes lib-owned captraw header';
    if(tree==='lib'&&/^captraw\/(?:protocol|rpc)\//.test(include))return 'lib includes core-owned header';
  }
  if(include.startsWith('..')){
    const resolved=resolve(dirname(file),include);
    if(!resolved.startsWith(trees[tree]+sep))return 'relative include escapes tree';
  }
  return null;
}

test('core and lib C/C++ includes stay inside their own trees',async()=>{
  for(const tree of ['core','lib']){
    const entries=await includes(tree);
    assert.ok(entries.length>=40,`${tree}: expected at least 40 includes, found ${entries.length}`);
    const violations=[];
    for(const entry of entries){
      const reason=crossTreeViolation(tree,entry);
      if(reason)violations.push(`${relative(root,entry.file)}:${entry.line}: ${entry.include} (${reason})`);
    }
    assert.deepEqual(violations,[],`${tree} cross-tree include violations`);
  }
});

test('core and lib CMake trees do not pull in sibling repositories',async()=>{
  for(const tree of ['core','lib']){
    const base=trees[tree];
    const files=(await walk(base)).filter(file=>/CMakeLists\.txt$|\.cmake$/.test(file));
    assert.ok(files.length>=1,`${tree}: no CMake files found`);
    const violations=[];
    for(const file of files){
      const text=await readFile(file,'utf8');
      for(const [index,line] of text.split(/\r?\n/).entries()){
        const code=line.replace(/#.*$/,'');
        if(!code.trim())continue;
        for(const match of code.matchAll(/(?:^|[\s"'(])((?:\.\.\/)+(?:core|lib|native|apps|packages))(?=[/\s"')]|$)/g)){
          const target=match[1];
          if(tree==='core'&&/(?:^|\/)(?:lib|native|apps|packages)(?:\/|$)/.test(target)){
            violations.push(`${relative(root,file)}:${index+1}: ${target}`);
          }
          if(tree==='lib'&&/(?:^|\/)(?:core|native|apps|packages)(?:\/|$)/.test(target)){
            violations.push(`${relative(root,file)}:${index+1}: ${target}`);
          }
        }
        if(/(?:^|["'\s(])(?:native|apps|packages)\//.test(code)){
          violations.push(`${relative(root,file)}:${index+1}: sibling path`);
        }
      }
    }
    assert.deepEqual(violations,[],`${tree} cross-tree CMake references`);
  }
});
