const by=id=>document.getElementById(id);let rows=[];
function show(){const scene=by("scene").value;const left=rows.find(r=>r.scene===scene&&r.preset===by("left").value),right=rows.find(r=>r.scene===scene&&r.preset===by("right").value);if(!left||!right)return;
 for(const [side,row] of [["left",left],["right",right]]){by(side+"-img").src=row.file;by(side+"-cap").textContent=`${row.preset} · ${row.width} × ${row.height}`;by(side+"-download").href=row.file;}
 by("status").textContent=`${scene} · ${left.preset} / ${right.preset} · frame ${left.frames}`;
 by("receipt").textContent=JSON.stringify([left,right],null,2);
}
try{const r=await fetch("frames.json");if(!r.ok)throw Error("Missing captures");rows=await r.json();if(rows.length!==9)throw Error("Incomplete capture set");
for(const id of ["scene","left","right"])by(id).addEventListener("change",show);
by("reset").addEventListener("click",()=>{by("scene").value="mandelbrot";by("left").value="clean";by("right").value="trinitron";show()});show();
}catch(e){by("status").textContent="Native captures unavailable. Reload to retry.";for(const k of ["scene","left","right","reset"])by(k).disabled=true;throw e}
