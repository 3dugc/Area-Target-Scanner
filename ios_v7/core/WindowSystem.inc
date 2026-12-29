// Block normal equations for image observations and relative tracking factors.
// Each observation contributes to precisely one scalar depth variable.
bool Window::State::addImage(int i,double scale) {
    const Frame& frame=*cameras[i];
    const auto& K=frame.k;
    const Pose& t=T[i];
    int good=0;
    for(int j=0;j<frame.obs.count;j++){
        auto& o=rows[start[i]+j];
        auto& a=landmarks[o.local];
        const auto& p=frame.obs.features[j];
        const Vec Q=t.R*Vec(p.nx,p.ny,p.nz);
        const Vec P=t.R*Vec(p.x,p.y,p.z)+t.t+a.z*Q;
        o.cross=Delta::all(0.);
        if(!(P[2]>.10))continue;
        const double inv=1./P[2],x=P[0]*inv,y=P[1]*inv;
        const double rx=K.fx*x+K.cx-p.u,ry=K.fy*y+K.cy-p.v;
        const double err=rx*rx+ry*ry;
        if(!(err<=64.*64.))continue;
        good+=err<24.*24.;
        const Vec u(K.fx*inv,0.,-K.fx*x*inv),v(0.,K.fy*inv,-K.fy*y*inv);
        const Vec cu=P.cross(u),cv=P.cross(v);
        const Delta U(cu[0],cu[1],cu[2],u[0],u[1],u[2]);
        const Delta V(cv[0],cv[1],cv[2],v[0],v[1],v[2]);
        const double du=u.dot(Q),dv=v.dot(Q),q=1.+err/squared(scale);
        const double w=1./(144.*q*std::sqrt(q));
        a.precision+=w*(du*du+dv*dv);
        a.gradient+=w*(du*rx+dv*ry);
        for(int r=0;r<6;r++) {
            const double u0=w*U[r],v0=w*V[r];
            o.cross[r]=u0*du+v0*dv;
            g[o.base+r]+=u0*rx+v0*ry;
            for(int c=0;c<6;c++)H[o.base+r][o.base+c]+=u0*U[c]+v0*V[c];
        }
    }
    return good>=10;
}
void Window::State::addTracking(int i) {
    const auto& link=links[i];
    const Pose pred=link.transform*T[n-1];
    const Mat R=T[i].R*pred.R.t();
    const Vec t=T[i].t-R*pred.t,phi=logSO(R);
    const double theta=cv::norm(phi);
    const double factor=theta<.001?1./12.+theta*theta/720.:
        (1.-.5*theta/std::tan(.5*theta))/(theta*theta);
    const Mat h=skew(phi),common=Mat::eye()+factor*(h*h),p=skew(t);
    Info A=Info::eye(),G=Info::zeros();
    for(int r=0;r<3;r++)for(int c=0;c<3;c++){
        A(r,c)=common(r,c)-.5*h(r,c);
        A(r+3,c)=-p(r,c);
        G(r,c)=-common(r,c)-.5*h(r,c);
        G(r+3,c+3)=-R(r,c);
    }
    const Info B=G*link.adj;
    const double sq=link.turnInfo*phi.dot(phi)+link.shiftInfo*t.dot(t);
    const Delta residual(phi[0],phi[1],phi[2],t[0],t[1],t[2]);
    const int l=6*i,r=6*(n-1);
    for(int k=0;k<6;k++){
        const double w=(k<3?link.turnInfo:link.shiftInfo)/(1.+sq/16.);
        for(int j=0;j<6;j++){
            const double a=w*A(k,j),b=w*B(k,j);
            g[l+j]+=a*residual[k];g[r+j]+=b*residual[k];
            for(int c=0;c<6;c++){
                H[l+j][l+c]+=a*A(k,c);H[l+j][r+c]+=a*B(k,c);
                H[r+j][l+c]+=b*A(k,c);H[r+j][r+c]+=b*B(k,c);
            }
        }
    }
}
bool Window::State::solve() {
    const int count=6*n;
    for(double scale:{14.,10.,8.,6.}) {
        std::fill_n(g,count,0.);
        for(int i=0;i<count;++i)std::fill_n(H[i],count,0.);
        for(int j=0;j<m;++j) {
            auto& a=landmarks[j];
            a.precision=1./squared(.03);
            a.gradient=a.z*a.precision;
        }
        for(int i=0;i<n;++i)if(!addImage(i,scale))return false;
        for(int i=0;i<n-1;++i)addTracking(i);
        // Eliminate each depth independently. Traverse only cameras observing it.
        for(int j=0;j<m;++j) {
            const auto& a=landmarks[j];
            const double inv=1./a.precision;
            for(int e=a.first;e!=-1;e=rows[e].next) {
                const auto& x=rows[e];
                const Delta f=x.cross*inv;
                for(int k=0;k<6;k++)g[x.base+k]-=f[k]*a.gradient;
                for(int b=a.first;b!=-1;b=rows[b].next) {
                    const auto& y=rows[b];
                    for(int k=0;k<6;k++)for(int l=0;l<6;l++)
                        H[x.base+k][y.base+l]-=f[k]*y.cross[l];
                }
            }
        }
        for(int i=0;i<count;i++)g[i]=-g[i];
        cv::Mat A(count,count,CV_64F,H[0],sizeof(H[0])),rhs(count,1,CV_64F,g),x(count,1,CV_64F,dx);
        if(!cv::solve(A,rhs,x,cv::DECOMP_CHOLESKY))return false;
        for(int j=0;j<m;j++){
            auto& a=landmarks[j];
            double value=-a.gradient;
            for(int e=a.first;e!=-1;e=rows[e].next){
                const auto& v=rows[e];
                for(int k=0;k<6;k++)value-=v.cross[k]*dx[v.base+k];
            }
            if(!std::isfinite(value))return false;
            a.z=std::clamp(a.z+value/a.precision,-a.bound,a.bound);
        }
        for(int i=0;i<n;i++){
            Delta change;
            std::copy_n(dx+6*i,6,change.val);
            if(!(cv::norm(change)<=.20))return false;
            T[i]=step(change)*T[i];
        }
    }
    return true;
}
