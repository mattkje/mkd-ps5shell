// Finds 32-bit constants built with movw/movt (low/high halves in two instructions, so they never
// appear as 4 bytes in a row) and decompiles the functions using any of the given values.
// usage (headless): -postScript FindMovwMovt.java <out.c> <hex> [<hex>...]
//@category MKD
import ghidra.app.decompiler.*;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.scalar.Scalar;
import java.io.*;
import java.util.*;

public class FindMovwMovt extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        Map<Long, Set<Function>> hits = new LinkedHashMap<>();
        for (int i = 1; i < a.length; i++) hits.put(Long.parseLong(a[i].replace("0x", ""), 16), new TreeSet<>((x, y) -> x.getEntryPoint().compareTo(y.getEntryPoint())));
        Listing listing = currentProgram.getListing();
        Map<String, Long> low = new HashMap<>();  // register -> pending movw value
        InstructionIterator it = listing.getInstructions(true);
        while (it.hasNext()) {
            Instruction ins = it.next();
            String m = ins.getMnemonicString().toLowerCase();
            if (m.startsWith("movw") && ins.getNumOperands() == 2) {
                Scalar s = ins.getScalar(1);
                if (s != null) low.put(ins.getDefaultOperandRepresentation(0), s.getUnsignedValue() & 0xFFFF);
            } else if (m.startsWith("movt") && ins.getNumOperands() == 2) {
                String reg = ins.getDefaultOperandRepresentation(0);
                Scalar s = ins.getScalar(1);
                Long lo = low.remove(reg);
                if (s != null && lo != null) {
                    long v = ((s.getUnsignedValue() & 0xFFFF) << 16) | lo;
                    Set<Function> fs = hits.get(v);
                    if (fs != null) { Function f = getFunctionContaining(ins.getAddress()); if (f != null) fs.add(f); }
                }
            }
        }
        DecompInterface dec = new DecompInterface();
        dec.openProgram(currentProgram);
        try (PrintWriter w = new PrintWriter(new File(a[0]))) {
            for (Map.Entry<Long, Set<Function>> e : hits.entrySet()) {
                w.printf("// ##### 0x%08X: %d functions%n", e.getKey(), e.getValue().size());
                for (Function f : e.getValue()) {
                    DecompileResults r = dec.decompileFunction(f, 120, monitor);
                    w.printf("// ===== %s @ %s =====%n", f.getName(), f.getEntryPoint());
                    w.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// failed");
                }
            }
        }
        dec.dispose();
    }
}
