#include "android.hpp"

namespace sg {
std::optional<u64> Android::displayApi(const string& sig,const Words& args) {
    auto obj=[&](unsigned n)->Object& {return object(args.at(n));};
    if(sig==string(gameRoot)+"Game.runOnUiThread(Ljava/lang/Runnable;)V") {
        const auto& kind=obj(1).kind;
        for(auto suffix:{"Game$2","Game$3","Game$4","Game$9","Game$10"})
            if(kind==string(gameRoot)+suffix) return invokeDex(kind+".run()V",{args.at(1)},1);
        throw Unsupported("UI runnable "+kind);
    }
    if(sig=="android/widget/ProgressBar.getVisibility()I") return instanceFields.at(args[0]).at("visibility");
    if(sig=="android/widget/ProgressBar.setVisibility(I)V") {
        instanceFields.at(args[0]).at("visibility")=args.at(1);return 0;
    }
    if(sig=="android/app/ProgressDialog.<init>(Landroid/content/Context;)V") {
        auto window=newRef({"android/view/Window","progress"});
        instanceFields[args[0]]["window"]=window;
        instanceFields[window]["decor"]=newRef({"android/view/View","progress"});
        return 0;
    }
    if(sig=="android/app/ProgressDialog.getWindow()Landroid/view/Window;")
        return instanceFields.at(args[0]).at("window");
    if(sig=="android/app/ProgressDialog.show()V" || sig=="android/app/ProgressDialog.dismiss()V" ||
       sig=="android/app/ProgressDialog.cancel()V") {
        const bool visible=sig.ends_with(".show()V");
        instanceFields.at(args[0])["visible"]=visible;
        std::cout<<"PC_PROGRESS loading_circle="<<(visible?"show":"dismiss")<<"\n";
        return 0;
    }
    if(sig=="android/app/ProgressDialog.requestWindowFeature(I)Z" && args.at(1)==1) {
        instanceFields.at(args[0])["noTitle"]=1;return 1;
    }
    if(sig=="android/app/ProgressDialog.setCancelable(Z)V" || sig=="android/app/ProgressDialog.setProgressStyle(I)V" ||
       sig=="android/app/ProgressDialog.setOnKeyListener(Landroid/content/DialogInterface$OnKeyListener;)V" ||
       sig=="android/app/ProgressDialog.setContentView(I)V" || sig=="android/view/Window.setBackgroundDrawableResource(I)V") {
        instanceFields[args[0]][sig]=args.at(1);return 0;
    }
    if(sig=="android/widget/TextView.<init>(Landroid/content/Context;)V") {
        instanceFields[args.at(0)]["context"]=args.at(1);
        return 0;
    }
    if(sig=="android/widget/TextView.setText(Ljava/lang/CharSequence;)V" ||
       sig=="android/widget/TextView.setContentDescription(Ljava/lang/CharSequence;)V") {
        bool visible=sig.starts_with("android/widget/TextView.setText(");
        const auto id=args.at(0);
        require(!args.at(1) || obj(1).kind=="java/lang/String","non-string TextView input");
        instanceFields[id][visible?"text":"description"]=args.at(1);
        auto text=args.at(1)?string_view(obj(1).value):string_view{};
        if(visible) screen.ui.setLabel(id,text);
        else obj(0).aux=string(text);
        return 0;
    }
    if(sig=="android/widget/TextView.setTextSize(F)V" || sig=="android/widget/TextView.setGravity(I)V" ||
       sig=="android/widget/TextView.setBackgroundColor(I)V" || sig=="android/widget/TextView.setTextColor(I)V") {
        instanceFields[args.at(0)][sig]=args.at(1);
        return 0;
    }
    if(sig=="android/widget/Toast.makeText(Landroid/content/Context;Ljava/lang/CharSequence;I)Landroid/widget/Toast;") {
        require(obj(1).kind=="java/lang/String","non-string toast");
        return newRef({"android/widget/Toast",obj(1).value});
    }
    if(sig=="android/widget/Toast.getView()Landroid/view/View;")
        return newRef({"android/view/View","notification"});
    if(sig=="android/view/View.getWindowVisibility()I" && obj(0).value=="notification")
        return 8; // The offline host has no Android notification window.
    if(sig=="android/widget/Toast.show()V") {
        screen.ui.toast(obj(0).value);
        return 0;
    }
    if(sig=="java/util/concurrent/atomic/AtomicBoolean.<init>()V") {
        instanceFields[args.at(0)]["boolean"]=0;return 0;
    }
    if(sig=="java/util/concurrent/atomic/AtomicBoolean.compareAndSet(ZZ)Z") {
        auto& bit=instanceFields.at(args.at(0)).at("boolean");
        if(bit!=args.at(1)) return 0;
        bit=!!args.at(2);
        return 1;
    }
    return std::nullopt;
}

}
