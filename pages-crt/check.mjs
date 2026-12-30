import assert from "node:assert/strict";
import fs from "node:fs";
import crypto from "node:crypto";
import {chromium} from "playwright";
const base=process.argv[2]||"http://127.0.0.1:8038/";
const rows=JSON.parse(fs.readFileSync("build-crt/frames.json"));
assert.equal(rows.length,9);
const browser=await chromium.launch({headless:true});
for(const viewport of [{width:1280,height:800},{width:360,height:780}]){
 const page=await browser.newPage({viewport});const errors=[];page.on("pageerror",e=>errors.push(e.message));await page.goto(base);
 await page.getByText("mandelbrot · clean / trinitron · frame 30",{exact:true}).waitFor();
 assert.deepEqual(await (await page.request.get(new URL("frames.json",base).href)).json(),rows);
 for(const scene of ["mandelbrot","julia","solids"])for(const preset of ["clean","trinitron","vhs"]){
   await page.locator("#scene").selectOption({value:scene});await page.locator("#left").selectOption({value:preset});await page.locator("#right").selectOption({value:"vhs"});
   await page.getByText(`${scene} · ${preset} / vhs · frame 30`,{exact:true}).waitFor();
   const row=rows.find(r=>r.scene===scene&&r.preset===preset);
   assert.equal(await page.locator("#left-img").getAttribute("src"),row.file);
   assert.equal(await page.locator("#left-download").getAttribute("href"),row.file);
   const res=await page.request.get(new URL(row.file,base).href);
   assert.equal(crypto.createHash("sha256").update(await res.body()).digest("hex"),row.sha256);
   await page.waitForFunction(()=>["left-img","right-img"].every(id=>document.getElementById(id).complete&&document.getElementById(id).naturalWidth===320&&document.getElementById(id).naturalHeight===240));
   const distinct=await page.locator("#left-img").evaluate(im=>{const c=document.createElement("canvas");c.width=im.naturalWidth;c.height=im.naturalHeight;const t=c.getContext("2d");t.drawImage(im,0,0);const d=t.getImageData(0,0,c.width,c.height).data;return new Set(d.filter((_,i)=>i%4!==3)).size;});
   assert(distinct>8,"expected nontrivial raster");
 }
 await page.getByRole("button",{name:"Reset"}).click();await page.getByText("mandelbrot · clean / trinitron · frame 30",{exact:true}).waitFor();
 assert.equal(await page.locator("#right-download").getAttribute("href"),"mandelbrot-trinitron.png");
 assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));assert.deepEqual(errors,[]);await page.close();
}
await browser.close();console.log("Nine exact native CRT PNGs, decoded dimensions/content, scene/preset selection, download, reset, desktop/mobile verified.");
